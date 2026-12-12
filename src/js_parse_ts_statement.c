// TypeScript dialect (see js_parse_ts.h): statements and declarations --
// decorators and modifiers, interfaces, type aliases, enums, namespaces,
// classes, functions with overloads, and TS's import/export forms
// (tsc's parser.ts, "DECLARATIONS").

#include <string.h>

#include "js_parse_ts.h"

static bool is_function_context(const JsTokContext *c) { return c && strcmp(c->token, "function") == 0; }

static void ts_next(JsParser *p) { JSP_V(p, next)(p, false); }

static JsNodeList empty_list(void) {
    JsNodeList l;
    l.items = NULL;
    l.count = 0;
    return l;
}

// The token's text as a word: a name's value, a keyword's keyword, else ""
// (copied: the token moves on).
static StrView current_word(JsParser *p) {
    if (p->type == &jt_name) return jsp_tmp_str(p, str_view(&p->value));
    return sv_from_cstr(p->type->keyword ? p->type->keyword : "");
}

void tsp_mods_init(TspMods *m) {
    memset(m, 0, sizeof *m);
    JsPos zero = {1, 0};
    m->start = -1;
    m->startLoc = zero;
    m->afterDecorators = -1;
    m->afterDecoratorsLoc = zero;
    m->access = sv_make(NULL, 0);
    m->exportPos = -1;
    m->exportLoc = zero;
    m->innerStart = -1;
    m->innerLoc = zero;
}

// ---------------------------------------------------------------- decorators / modifiers

typedef struct RestoreBool {
    JspUnwind u;
    bool *flag;
    bool saved;
} RestoreBool;

static void restore_bool_unwind(JsParser *p, JspUnwind *self) {
    (void)p;
    RestoreBool *r = (RestoreBool *)self;
    *r->flag = r->saved;
}

JsNode *tsp_tsParseDecorator(JsParser *p) {
    JsNode *node = jsp_startNode(p);
    jsp_expect(p, &jt_at);
    bool saved = p->inDecorator;
    p->inDecorator = true;
    RestoreBool g;
    g.flag = &p->inDecorator;
    g.saved = saved;
    jsp_unwind_push(p, &g.u, restore_bool_unwind);
    jn_expression(node) = JSP_V(p, parseExprSubscripts)(p, NULL, JSP_FORINIT_NO);
    jsp_unwind_pop(p, &g.u);
    p->inDecorator = saved;
    return jsp_finishNode(p, node, JSN_Decorator);
}

JsNodeVec tsp_tsParseDecorators(JsParser *p) {
    JsNodeVec d = JSP_NVEC_INIT;
    while (p->type == &jt_at) jsp_nvec_push(p, &d, tsp_tsParseDecorator(p));
    return d;
}

static bool la_next_can_follow_modifier_same_line(JsParser *p, void *ctx) {
    (void)ctx;
    ts_next(p);
    return !tsp_hasPrecedingLineBreak(p) && tsp_canFollowModifier(p);
}

bool tsp_tsTryParseModifier(JsParser *p, TspMods *m, bool permitConst, bool stopOnStaticBlock) {
    int s = p->start;
    JsPos sl = p->startLoc;
    StrView word = current_word(p);
    if (p->type == &jt__const && permitConst) {
        // tryParse(nextTokenIsOnSameLineAndCanFollowModifier): consumes `const`
        bool ok = tsp_lookAhead(p, la_next_can_follow_modifier_same_line, NULL);
        if (!ok) return false;
        ts_next(p);
    } else if (stopOnStaticBlock && tsp_isWord(p, "static") && tsp_peekIs(p, &jt_braceL)) {
        return false;
    } else if (m->static_ && tsp_isWord(p, "static")) {
        return false;
    } else if (!tsp_parseAnyContextualModifier(p)) {
        return false;
    }
    if (m->start < 0) {
        m->start = s;
        m->startLoc = sl;
    }
    if (m->afterDecorators < 0) {
        m->afterDecorators = s;
        m->afterDecoratorsLoc = sl;
    }
    ++m->count;
    if (sv_eq_cstr(word, "export")) {
        m->exp = true;
        m->exportPos = s;
        m->exportLoc = sl;
        m->innerStart = -1;
    } else if (sv_eq_cstr(word, "default")) {
        m->def = true;
        m->innerStart = -1;
    } else {
        if (m->innerStart < 0) {
            m->innerStart = s;
            m->innerLoc = sl;
        }
        if (sv_eq_cstr(word, "declare")) m->decl = true;
        else if (sv_eq_cstr(word, "abstract")) m->abstract_ = true;
        else if (sv_eq_cstr(word, "async")) m->async_ = true;
        else if (sv_eq_cstr(word, "const")) m->const_ = true;
        else if (sv_eq_cstr(word, "static")) m->static_ = true;
        else if (sv_eq_cstr(word, "readonly")) m->readonly_ = true;
        else if (sv_eq_cstr(word, "override")) m->override_ = true;
        else if (sv_eq_cstr(word, "accessor")) m->accessor_ = true;
        else if (sv_eq_cstr(word, "in")) m->in_ = true;
        else if (sv_eq_cstr(word, "out")) m->out_ = true;
        else if (sv_eq_cstr(word, "public") || sv_eq_cstr(word, "private") || sv_eq_cstr(word, "protected"))
            m->access = jsp_str(p, word);
    }
    return true;
}

static void parse_mod_decorators(JsParser *p, TspMods *m) {
    while (p->type == &jt_at) {
        int s = p->start;
        JsPos sl = p->startLoc;
        if (m->start < 0) {
            m->start = s;
            m->startLoc = sl;
        }
        if (m->innerStart < 0 && m->exp) {
            m->innerStart = s;
            m->innerLoc = sl;
        }
        JsNode *d = tsp_tsParseDecorator(p);
        jsp_nvec_push(p, &m->decorators, d);
    }
}

void tsp_tsParseModifiers(JsParser *p, TspMods *m, bool allowDecorators, bool permitConst, bool stopOnStaticBlock) {
    if (allowDecorators && p->type == &jt_at) {
        parse_mod_decorators(p, m);
        // decorators before the modifiers: the declaration starts at them
        // unless an `export` follows (tsc's export node starts at `export`)
        if (m->decorators.len != 0) {
            m->innerStart = m->start;
            m->innerLoc = m->startLoc;
        }
    }
    int before = m->count;
    while (tsp_tsTryParseModifier(p, m, permitConst, stopOnStaticBlock)) {
    }
    if (m->count > before && allowDecorators && p->type == &jt_at) {
        parse_mod_decorators(p, m);
        while (tsp_tsTryParseModifier(p, m, permitConst, stopOnStaticBlock)) {
        }
    }
}

// isDeclaration (consumes tokens: call inside lookAhead).
bool tsp_tsIsDeclaration(JsParser *p) {
    for (;;) {
        if (p->type == &jt__var || p->type == &jt__const || p->type == &jt__function || p->type == &jt__class ||
            tsp_isWord(p, "let") || tsp_isWord(p, "enum"))
            return true;
        if (p->type == &jt_at) return true;
        if (tsp_isWord(p, "using")) {
            ts_next(p);
            return (tsp_isIdentToken(p) || p->type == &jt_braceL) && !tsp_hasPrecedingLineBreak(p);
        }
        if (tsp_isWord(p, "await")) {
            ts_next(p);
            if (!tsp_isWord(p, "using") || tsp_hasPrecedingLineBreak(p)) return false;
            ts_next(p);
            return (tsp_isIdentToken(p) || p->type == &jt_braceL) && !tsp_hasPrecedingLineBreak(p);
        }
        if (tsp_isWord(p, "interface") || tsp_isWord(p, "type")) {
            ts_next(p);
            return tsp_isIdentToken(p) && !tsp_hasPrecedingLineBreak(p);
        }
        if (tsp_isWord(p, "module") || tsp_isWord(p, "namespace")) {
            ts_next(p);
            return (tsp_isIdentToken(p) || p->type == &jt_string) && !tsp_hasPrecedingLineBreak(p);
        }
        if (tsp_isWord(p, "abstract") || tsp_isWord(p, "accessor") || tsp_isWord(p, "async") ||
            tsp_isWord(p, "declare") || tsp_isWord(p, "private") || tsp_isWord(p, "protected") ||
            tsp_isWord(p, "public") || tsp_isWord(p, "readonly")) {
            bool wasDeclare = tsp_isWord(p, "declare");
            ts_next(p);
            if (tsp_hasPrecedingLineBreak(p)) return false;
            if (wasDeclare && tsp_isWord(p, "type")) return true;
            continue;
        }
        if (tsp_isWord(p, "global")) {
            ts_next(p);
            return p->type == &jt_braceL || tsp_isIdentToken(p) || p->type == &jt__export;
        }
        if (p->type == &jt__import) {
            ts_next(p);
            return p->type == &jt_string || p->type == &jt_star || p->type == &jt_braceL ||
                   tsp_isIdentOrKeywordToken(p);
        }
        if (p->type == &jt__export) {
            ts_next(p);
            const JsTokenType *cur = p->type;
            bool curIsAs = tsp_isWord(p, "as");
            if (tsp_isWord(p, "type")) {
                TspPeek pk = tsp_peek(p);
                cur = pk.type;
                curIsAs = pk.type == &jt_name && sv_eq_cstr(pk.value, "as");
            }
            if (cur == &jt_eq || cur == &jt_star || cur == &jt_braceL || cur == &jt__default || curIsAs ||
                cur == &jt_at)
                return true;
            continue;
        }
        if (tsp_isWord(p, "static")) {
            ts_next(p);
            continue;
        }
        return false;
    }
}

static bool la_is_declaration(JsParser *p, void *ctx) {
    (void)ctx;
    return tsp_tsIsDeclaration(p);
}

bool tsp_tsIsStartOfDeclaration(JsParser *p) { return tsp_lookAhead(p, la_is_declaration, NULL); }

// ---------------------------------------------------------------- statements

static bool la_next_is_lt(JsParser *p, void *ctx) {
    (void)ctx;
    ts_next(p);
    return tsp_isLt(p);
}

static bool la_next_ident_brace_bracket(JsParser *p, void *ctx) {
    (void)ctx;
    ts_next(p);
    return tsp_isIdentToken(p) || p->type == &jt_braceL || p->type == &jt_bracketL;
}

static bool la_using_binding(JsParser *p, void *ctx) {
    (void)ctx;
    return tsp_tsNextIsUsingBinding(p, false);
}

static bool la_using_binding_disallow_of(JsParser *p, void *ctx) {
    (void)ctx;
    return tsp_tsNextIsUsingBinding(p, true);
}

static bool la_await_using_binding(JsParser *p, void *ctx) {
    (void)ctx;
    ts_next(p);
    return tsp_isWord(p, "using") && tsp_tsNextIsUsingBinding(p, false);
}

static JsNode *parse_statement_body(JsParser *p, const char *ctx, bool topLevel, JspSvVec *exports) {
    if (p->type == &jt_at) return tsp_tsParseDeclaration(p, exports);
    if (p->type == &jt__import && tsp_lookAhead(p, la_next_is_lt, NULL)) {
        // `import<T>(...)` / `import<T>`: an expression statement
        JsNode *node = jsp_startNode(p);
        JsNode *expr = JSP_V(p, parseExpression)(p, JSP_FORINIT_NO, NULL);
        return JSP_V(p, parseExpressionStatement)(p, node, expr);
    }
    bool maybeDecl = false;
    if (p->type == &jt__const || p->type == &jt__export || p->type == &jt__import) {
        maybeDecl = true;
    } else if (p->type == &jt_name && !p->containsEsc) {
        static const char *const kWords[] = {"async",    "interface", "type",     "module", "namespace",
                                             "declare",  "abstract",  "accessor", "private", "protected",
                                             "public",   "static",    "readonly", "global",  "enum"};
        for (size_t i = 0; i < sizeof kWords / sizeof kWords[0]; i++)
            if (jsp_value_is(p, kWords[i])) maybeDecl = true;
    }
    if (maybeDecl && tsp_tsIsStartOfDeclaration(p)) return tsp_tsParseDeclaration(p, exports);
    if (ctx) {
        // tsc parses declarations as statements anywhere (the checker
        // reports the ones in the wrong place).
        JsNode *node = jsp_startNode(p);
        if (p->type == &jt__function) return JSP_V(p, parseFunctionStatement)(p, node, false, false);
        if (p->type == &jt__class) return JSP_V(p, parseClass)(p, node, 1);
        if (p->type == &jt__const ||
            (tsp_isWord(p, "let") && tsp_lookAhead(p, la_next_ident_brace_bracket, NULL))) {
            StrView kind = p->type == &jt__const ? SV_LIT("const") : SV_LIT("let");
            return JSP_V(p, parseVarStatement)(p, node, jsp_str(p, kind), false);
        }
    }
    if (tsp_isWord(p, "using") && tsp_lookAhead(p, la_using_binding, NULL)) {
        JsNode *node = jsp_startNode(p);
        ts_next(p);
        JSP_V(p, parseVar)(p, node, false, SV_LIT("using"), false);
        jsp_semicolon(p);
        return jsp_finishNode(p, node, JSN_VariableDeclaration);
    }
    if (tsp_isWord(p, "await") && tsp_lookAhead(p, la_await_using_binding, NULL)) {
        JsNode *node = jsp_startNode(p);
        ts_next(p);
        ts_next(p);
        JSP_V(p, parseVar)(p, node, false, SV_LIT("await using"), false);
        jsp_semicolon(p);
        return jsp_finishNode(p, node, JSN_VariableDeclaration);
    }
    if ((tsp_isWord(p, "using") || tsp_isWord(p, "await")) && !p->containsEsc) {
        // not a declaration by tsc's rules (acorn's `using` paths differ):
        // an expression statement, or a label
        JsNode *node = jsp_startNode(p);
        StrView name = jsp_tmp_str(p, str_view(&p->value));
        JsNode *expr = JSP_V(p, parseExpression)(p, JSP_FORINIT_NO, NULL);
        if (expr->type == JSN_Identifier && jsp_eat(p, &jt_colon))
            return JSP_V(p, parseLabeledStatement)(p, node, name, expr, ctx);
        return JSP_V(p, parseExpressionStatement)(p, node, expr);
    }
    if (tsp_isWord(p, "let") && !ctx) {
        // tsc: `let` followed by an identifier, `[` or `{` declares.
        bool decl = tsp_lookAhead(p, la_next_ident_brace_bracket, NULL);
        if (decl) {
            JsNode *node = jsp_startNode(p);
            return JSP_V(p, parseVarStatement)(p, node, SV_LIT("let"), false);
        }
    }
    return jsp_parseStatement(p, ctx, topLevel, exports);
}

JsNode *tsp_parseStatement(JsParser *p, const char *ctx, bool topLevel, JspSvVec *exports) {
    JspDepthGuard guard;
    jsp_depth_enter(p, &guard);
    JsNode *r = parse_statement_body(p, ctx, topLevel, exports);
    jsp_depth_leave(p, &guard);
    return r;
}

typedef struct AmbientGuard {
    JspUnwind u;
    bool decl;
} AmbientGuard;

static void ambient_unwind(JsParser *p, JspUnwind *self) {
    AmbientGuard *g = (AmbientGuard *)self;
    if (g->decl) --p->inAmbient;
}

JsNode *tsp_tsParseDeclaration(JsParser *p, JspSvVec *exports) {
    (void)exports;
    TspMods m;
    tsp_mods_init(&m);
    int s = p->start;
    JsPos sl = p->startLoc;
    tsp_tsParseModifiers(p, &m, true, false, false);
    if (m.start < 0) {
        m.start = s;
        m.startLoc = sl;
    }
    int innerStart = m.innerStart >= 0 ? m.innerStart : p->start;
    JsPos innerLoc = m.innerStart >= 0 ? m.innerLoc : p->startLoc;
    if (m.decl) ++p->inAmbient;
    AmbientGuard g;
    g.decl = m.decl;
    jsp_unwind_push(p, &g.u, ambient_unwind);
    JsNode *decl = tsp_tsParseDeclarationWorker(p, &m, innerStart, innerLoc);
    jsp_unwind_pop(p, &g.u);
    if (m.decl) --p->inAmbient;
    if (!m.exp) return decl;
    // `export` (and `export default`) as a modifier: wrap the declaration.
    JsNode *ex = jsp_startNodeAt(p, m.exportPos, m.exportLoc);
    jn_declaration(ex) = decl;
    if (m.def) return jsp_finishNode(p, ex, JSN_ExportDefaultDeclaration);
    jn_specifiers(ex) = empty_list();
    jn_source(ex) = NULL;
    jn_attributes(ex) = empty_list();
    if (decl->type == JSN_TSInterfaceDeclaration || decl->type == JSN_TSTypeAliasDeclaration ||
        jn_has_ts(decl, JS_TS_DECLARE))
        jn_set_ts(ex, JS_TS_TYPE_ONLY, true);
    return jsp_finishNode(p, ex, JSN_ExportNamedDeclaration);
}

static JsNode *set_declare(const TspMods *m, JsNode *n) {
    if (m->decl) jn_set_ts(n, JS_TS_DECLARE, true);
    return n;
}

JsNode *tsp_tsParseDeclarationWorker(JsParser *p, TspMods *m, int innerStart, JsPos innerLoc) {
    JsNode *node = jsp_startNodeAt(p, innerStart, innerLoc);
    node->tslist[0] = jsp_list(p, &m->decorators);
    if (p->type == &jt__var || p->type == &jt__const || tsp_isWord(p, "let") || tsp_isWord(p, "using") ||
        tsp_isWord(p, "await")) {
        StrView kind;
        if (tsp_isWord(p, "await")) {
            ts_next(p);
            if (!tsp_isWord(p, "using")) jsp_unexpected(p, -1);
            kind = SV_LIT("await using");
        } else {
            kind = p->type == &jt_name ? jsp_tmp_str(p, str_view(&p->value)) : sv_from_cstr(p->type->keyword);
        }
        ts_next(p);
        JSP_V(p, parseVar)(p, node, false, jsp_str(p, kind), false);
        jsp_semicolon(p);
        node->tslist[0] = empty_list();
        return set_declare(m, jsp_finishNode(p, node, JSN_VariableDeclaration));
    }
    if (p->type == &jt__function) {
        ts_next(p);
        node->tslist[0] = empty_list();
        JsNode *f = tsp_tsParseFunctionTs(p, node, true, m->async_, m->def, m->decl);
        return set_declare(m, f);
    }
    if (p->type == &jt__class) return set_declare(m, tsp_tsParseClassTs(p, node, true, m));
    if (tsp_isWord(p, "interface")) {
        node->tslist[0] = empty_list();
        return set_declare(m, tsp_tsParseInterface(p, node));
    }
    if (tsp_isWord(p, "type")) {
        node->tslist[0] = empty_list();
        return set_declare(m, tsp_tsParseTypeAlias(p, node));
    }
    if (tsp_isWord(p, "enum")) {
        node->tslist[0] = empty_list();
        return set_declare(m, tsp_tsParseEnum(p, node, m->const_));
    }
    if (tsp_isWord(p, "global") || tsp_isWord(p, "module") || tsp_isWord(p, "namespace")) {
        node->tslist[0] = empty_list();
        return set_declare(m, tsp_tsParseModule(p, node));
    }
    if (p->type == &jt__import) {
        node->tslist[0] = empty_list();
        return tsp_tsParseImportDeclaration(p, node);
    }
    if (p->type == &jt__export) {
        node->tslist[0] = empty_list();
        return tsp_tsParseExportDeclaration(p, node, NULL);
    }
    // modifiers or decorators with no declaration after them
    jsp_unexpected(p, -1);
}

// ---------------------------------------------------------------- variables

// nextTokenIsBindingIdentifierOrStartOfDestructuringOnSameLine.
bool tsp_tsNextIsUsingBinding(JsParser *p, bool disallowOf) {
    ts_next(p);
    if (disallowOf && tsp_isWord(p, "of")) {
        ts_next(p);
        return p->type == &jt_eq || p->type == &jt_semi || p->type == &jt_colon;
    }
    return (tsp_isIdentToken(p) || p->type == &jt_braceL) && !tsp_hasPrecedingLineBreak(p);
}

// parseErrorForMissingSemicolonAfter: tsc reports nothing when the
// statement is the bare identifier `declare` (`declare readonly\nx`).
JsNode *tsp_parseExpressionStatement(JsParser *p, JsNode *node, JsNode *expr) {
    jn_expression(node) = expr;
    bool bareDeclare = expr->type == JSN_Identifier && sv_eq_cstr(expr->str, "declare") && !p->containsEsc;
    if (bareDeclare)
        jsp_eat(p, &jt_semi);
    else
        jsp_semicolon(p);
    return jsp_finishNode(p, node, JSN_ExpressionStatement);
}

JsNode *tsp_parseThrowStatement(JsParser *p, JsNode *node) {
    ts_next(p);
    // tsc: a line break leaves the expression missing, without a diagnostic.
    if (tsp_hasPrecedingLineBreak(p)) {
        JsNode *id = jsp_startNodeAt(p, p->lastTokEnd, p->lastTokEndLoc);
        jn_argument(node) = jsp_finishNodeAt(p, id, JSN_Identifier, p->lastTokEnd, p->lastTokEndLoc);
    } else {
        jn_argument(node) = JSP_V(p, parseExpression)(p, JSP_FORINIT_NO, NULL);
    }
    jsp_semicolon(p);
    return jsp_finishNode(p, node, JSN_ThrowStatement);
}

static bool var_list_ends(JsParser *p) {
    return jsp_canInsertSemicolon(p) || p->type == &jt_semi || p->type == &jt__in || tsp_isWord(p, "of") ||
           p->type == &jt_arrow;
}

static bool la_for_var_of_empty(JsParser *p, void *ctx) {
    (void)ctx;
    ts_next(p);
    if (!tsp_isIdentToken(p)) return false;
    ts_next(p);
    return p->type == &jt_parenR;
}

// parseVariableDeclarationList. tsc leaves missing initializers (`const
// x;`), empty lists (`var;`) and trailing commas to the checker.
JsNode *tsp_parseVar(JsParser *p, JsNode *node, bool isFor, StrView kind, bool allowMissingInitializer) {
    (void)allowMissingInitializer;
    JsNodeVec decls = JSP_NVEC_INIT;
    node->kind = kind;
    // tsc canFollowContextualOfKeyword: `for (var of X)` is an empty list.
    if (isFor && tsp_isWord(p, "of") && tsp_lookAhead(p, la_for_var_of_empty, NULL)) {
        jn_declarations(node) = empty_list();
        return node;
    }
    bool first = true;
    for (;;) {
        bool startsBinding = p->type == &jt_name || p->type == &jt_bracketL || p->type == &jt_braceL;
        if (!startsBinding && var_list_ends(p) && (first || decls.len)) break;
        first = false;
        JsNode *decl = jsp_startNode(p);
        JSP_V(p, parseVarId)(p, decl, kind);
        if (p->type == &jt_eq) {
            ts_next(p);
            jn_init(decl) = JSP_V(p, parseMaybeAssign)(p, isFor ? JSP_FORINIT_YES : JSP_FORINIT_NO, NULL, false);
        } else {
            jn_init(decl) = NULL;
        }
        jsp_nvec_push(p, &decls, jsp_finishNode(p, decl, JSN_VariableDeclarator));
        if (!jsp_eat(p, &jt_comma)) break;
    }
    jn_declarations(node) = jsp_list(p, &decls);
    return node;
}

// parseForOrForInOrForOfStatement: `for await` anywhere, any number of
// declarations before `of`, initializers before `in`.
JsNode *tsp_parseForStatement(JsParser *p, JsNode *node) {
    ts_next(p);
    bool isAwait = tsp_isWord(p, "await");
    if (isAwait) ts_next(p);
    JspLabel lab;
    lab.name = sv_make(NULL, 0);
    lab.kind = 1;
    lab.statementStart = -1;
    array_push(&p->labels, lab);
    jsp_enterScope(p, 0);
    jsp_expect(p, &jt_parenL);
    JsNode *init = NULL;
    if (p->type != &jt_semi) {
        // tsc: var/let/const, `using` + binding on the same line (`of`
        // only when followed by = ; :), `await using` + binding.
        bool decl = p->type == &jt__var || p->type == &jt__const || tsp_isWord(p, "let");
        if (!decl && tsp_isWord(p, "using")) decl = tsp_lookAhead(p, la_using_binding_disallow_of, NULL);
        bool awaitUsing = !decl && tsp_isWord(p, "await") && tsp_lookAhead(p, la_await_using_binding, NULL);
        if (decl || awaitUsing) {
            JsNode *d = jsp_startNode(p);
            StrView kind = awaitUsing ? SV_LIT("await using")
                           : p->type == &jt_name ? jsp_tmp_str(p, str_view(&p->value))
                                                 : sv_from_cstr(p->type->keyword);
            if (awaitUsing) ts_next(p);
            ts_next(p);
            JSP_V(p, parseVar)(p, d, true, jsp_str(p, kind), false);
            init = jsp_finishNode(p, d, JSN_VariableDeclaration);
        } else {
            init = JSP_V(p, parseExpression)(p, JSP_FORINIT_YES, NULL);
        }
    }
    if (isAwait || (init && tsp_isWord(p, "of"))) {
        jsp_expectContextual(p, "of");
        jn_set(node, JS_FLAG_AWAIT, isAwait);
        if (init->type != JSN_VariableDeclaration) JSP_V(p, toAssignable)(p, init, false, NULL);
        jn_left(node) = init;
        jn_right(node) = JSP_V(p, parseMaybeAssign)(p, JSP_FORINIT_NO, NULL, false);
        jsp_expect(p, &jt_parenR);
        jn_body(node) = JSP_V(p, parseStatement)(p, "for", false, NULL);
        jsp_exitScope(p);
        p->labels.len--;
        return jsp_finishNode(p, node, JSN_ForOfStatement);
    }
    if (init && p->type == &jt__in) {
        if (init->type != JSN_VariableDeclaration) JSP_V(p, toAssignable)(p, init, false, NULL);
        return JSP_V(p, parseForIn)(p, node, init);
    }
    return JSP_V(p, parseFor)(p, node, init);
}

void tsp_parseVarId(JsParser *p, JsNode *decl, StrView kind) {
    (void)kind;
    JsNode *id = jn_id(decl) = JSP_V(p, parseBindingAtom)(p);
    if (p->type == &jt_prefix && jsp_value_is(p, "!") && !tsp_hasPrecedingLineBreak(p)) {
        ts_next(p);
        jn_set_ts(decl, JS_TS_DEFINITE, true);
    }
    if (p->type == &jt_colon) {
        jn_typeAnnotation(id) = tsp_tsParseTypeAnnotation(p);
        tsp_extendTo(p, id);
    }
}

JsNode *tsp_parseCatchClauseParam(JsParser *p) {
    JsNode *param = JSP_V(p, parseBindingAtom)(p);
    if (p->type == &jt_colon) {
        jn_typeAnnotation(param) = tsp_tsParseTypeAnnotation(p);
        tsp_extendTo(p, param);
    }
    if (jsp_eat(p, &jt_eq)) JSP_V(p, parseMaybeAssign)(p, JSP_FORINIT_NO, NULL, false);  // tsc parses it; the checker rejects it
    jsp_enterScope(p, param->type == JSN_Identifier ? SCOPE_SIMPLE_CATCH : 0);
    jsp_expect(p, &jt_parenR);
    return param;
}

JsNode *tsp_parseBreakContinueStatement(JsParser *p, JsNode *node, const char *keyword) {
    // Label checks are tsc's binder's.
    bool isBreak = strcmp(keyword, "break") == 0;
    ts_next(p);
    if (jsp_eat(p, &jt_semi) || jsp_insertSemicolon(p)) {
        jn_label(node) = NULL;
    } else if (!tsp_isIdentToken(p)) {
        jsp_unexpected(p, -1);
    } else {
        jn_label(node) = JSP_V(p, parseIdent)(p, false);
        jsp_semicolon(p);
    }
    return jsp_finishNode(p, node, isBreak ? JSN_BreakStatement : JSN_ContinueStatement);
}

JsNode *tsp_parseLabeledStatement(JsParser *p, JsNode *node, StrView maybeName, JsNode *expr, const char *context) {
    (void)context;
    int kind = p->type->isLoop ? 1 : p->type == &jt__switch ? 2 : 0;
    JspLabel lab;
    lab.name = jsp_str(p, maybeName);
    lab.kind = kind;
    lab.statementStart = p->start;
    array_push(&p->labels, lab);
    jn_body(node) = JSP_V(p, parseStatement)(p, "label", false, NULL);
    p->labels.len--;
    jn_label(node) = expr;
    return jsp_finishNode(p, node, JSN_LabeledStatement);
}

// ---------------------------------------------------------------- functions

JsNode *tsp_parseFunction(JsParser *p, JsNode *node, int statement, bool allowExpressionBody, bool isAsync,
                          JspForInit forInit) {
    (void)allowExpressionBody;
    (void)forInit;
    return tsp_tsParseFunctionTs(p, node, (statement & FUNC_STATEMENT) != 0, isAsync,
                                 (statement & FUNC_NULLABLE_ID) != 0, false);
}

// tsc's parseBindingIdentifier: `yield` / `await` are names here too
static bool binding_name(const JsParser *p) { return p->type == &jt_name && !jsp_value_is(p, "enum"); }

// After `function` (the current token is `*` or the name).
JsNode *tsp_tsParseFunctionTs(JsParser *p, JsNode *node, bool statement, bool isAsync, bool nullableId, bool declare) {
    const size_t ctxDepth = p->context.len;  // the `function` token's context is on top
    jsp_initFunction(p, node);
    jn_set(node, JS_FLAG_GENERATOR, jsp_eat(p, &jt_star));
    jn_set(node, JS_FLAG_ASYNC, isAsync);
    if (statement) {
        if (binding_name(p))
            jn_id(node) = JSP_V(p, parseIdent)(p, true);
        else if (nullableId)
            jn_id(node) = NULL;
        else
            jn_id(node) = JSP_V(p, parseIdent)(p, false);
    }
    int oldYieldPos = p->yieldPos, oldAwaitPos = p->awaitPos, oldAwaitIdentPos = p->awaitIdentPos;
    p->yieldPos = 0;
    p->awaitPos = 0;
    p->awaitIdentPos = 0;
    jsp_enterScope(p, SCOPE_FUNCTION | (jn_has(node, JS_FLAG_ASYNC) ? SCOPE_ASYNC : 0) |
                          (jn_has(node, JS_FLAG_GENERATOR) ? SCOPE_GENERATOR : 0));
    if (!statement) jn_id(node) = binding_name(p) ? JSP_V(p, parseIdent)(p, true) : NULL;
    jn_typeParameters(node) = tsp_tsTryParseTypeParameters(p);
    JSP_V(p, parseFunctionParams)(p, node);
    jn_returnType(node) = tsp_tsParseReturnType(p, false, false);
    JsNodeType t = statement ? JSN_FunctionDeclaration : JSN_FunctionExpression;
    if (p->type == &jt_braceL || !statement) {
        tsp_tsBlockContext(p);
        JSP_V(p, parseFunctionBody)(p, node, false, false, JSP_FORINIT_NO);
    } else {
        // An overload or a declaration: no body (parseFunctionBlockOrSemicolon).
        jsp_semicolon(p);
        jsp_exitScope(p);
        jn_body(node) = NULL;
        if (ctxDepth >= 1 && ctxDepth - 1 < p->context.len && is_function_context(p->context.items[ctxDepth - 1]))
            array_remove(&p->context, ctxDepth - 1);
        t = JSN_TSDeclareFunction;
    }
    if (declare) jn_set_ts(node, JS_TS_DECLARE, true);
    p->yieldPos = oldYieldPos;
    p->awaitPos = oldAwaitPos;
    p->awaitIdentPos = oldAwaitIdentPos;
    return jsp_finishNode(p, node, t);
}

void tsp_parseFunctionParams(JsParser *p, JsNode *node) {
    JsNodeVec params = tsp_tsParseParams(p);
    jn_params(node) = jsp_list(p, &params);
}

// ---------------------------------------------------------------- interfaces, aliases, enums, modules

JsNode *tsp_tsParseHeritageExpression(JsParser *p, JsNodeType t) {
    JsNode *node = jsp_startNode(p);
    JsNode *expr = JSP_V(p, parseExprSubscripts)(p, NULL, JSP_FORINIT_NO);
    if (expr->type == JSN_TSInstantiationExpression) {
        jn_expression(node) = jn_expression(expr);
        jn_typeArguments(node) = jn_typeArguments(expr);
    } else {
        jn_expression(node) = expr;
        if (tsp_isLt(p)) jn_typeArguments(node) = tsp_tsParseTypeArguments(p);
    }
    return jsp_finishNode(p, node, t);
}

static bool la_heritage_brace(JsParser *p, void *ctx) {
    (void)ctx;
    ts_next(p);
    if (p->type != &jt_braceR) return true;
    ts_next(p);
    return p->type == &jt_comma || p->type == &jt_braceL || p->type == &jt__extends || tsp_isWord(p, "implements");
}

// isListElement(HeritageClauseElement): the list may be empty (`extends {`
// is the body unless `{}` is followed by `,` `{` extends implements).
bool tsp_tsHeritageElementStarts(JsParser *p) {
    if (p->type == &jt_braceL) return tsp_lookAhead(p, la_heritage_brace, NULL);
    if (p->type == &jt__extends || tsp_isWord(p, "implements")) return false;
    return tsp_isIdentToken(p) || p->type == &jt__this || p->type == &jt__super || p->type == &jt__null ||
           p->type == &jt__true || p->type == &jt__false || p->type == &jt_num || p->type == &jt_string ||
           p->type == &jt_backQuote || p->type == &jt_parenL || p->type == &jt_bracketL ||
           p->type == &jt__function || p->type == &jt__class || p->type == &jt__new || p->type == &jt_regexp ||
           p->type == &jt__import || p->type == &jt_privateId;
}

JsNode *tsp_tsParseInterface(JsParser *p, JsNode *node) {
    ts_next(p);  // interface
    if (!tsp_isIdentToken(p)) jsp_unexpected(p, -1);
    jn_id(node) = JSP_V(p, parseIdent)(p, false);
    jn_typeParameters(node) = tsp_tsTryParseTypeParameters(p);
    JsNodeVec heritage = JSP_NVEC_INIT;
    while (p->type == &jt__extends || tsp_isWord(p, "implements")) {
        bool isExtends = p->type == &jt__extends;
        ts_next(p);
        while (tsp_tsHeritageElementStarts(p)) {
            JsNode *h = tsp_tsParseHeritageExpression(p, JSN_TSInterfaceHeritage);
            if (isExtends) jsp_nvec_push(p, &heritage, h);
            if (!jsp_eat(p, &jt_comma)) break;
        }
    }
    jn_extends_list(node) = jsp_list(p, &heritage);
    tsp_tsBlockContext(p);
    JsNode *body = jsp_startNode(p);
    JsNodeVec members = tsp_tsParseObjectTypeMembers(p);
    jn_body_list(body) = jsp_list(p, &members);
    jn_body(node) = jsp_finishNode(p, body, JSN_TSInterfaceBody);
    return jsp_finishNode(p, node, JSN_TSInterfaceDeclaration);
}

static JsNode *try_intrinsic_keyword(JsParser *p, void *ctx) {
    (void)ctx;
    JsNode *k = tsp_tsParseKeywordType(p, JSN_TSIntrinsicKeyword);
    return p->type == &jt_dot ? NULL : k;
}

JsNode *tsp_tsParseTypeAlias(JsParser *p, JsNode *node) {
    ts_next(p);  // type
    if (tsp_hasPrecedingLineBreak(p)) jsp_raiseRecoverable(p, p->start, SV_LIT("Line break not permitted here"));
    if (!tsp_isIdentToken(p)) jsp_unexpected(p, -1);
    jn_id(node) = JSP_V(p, parseIdent)(p, false);
    jn_typeParameters(node) = tsp_tsTryParseTypeParameters(p);
    jsp_expect(p, &jt_eq);
    JsNode *t = NULL;
    if (tsp_isWord(p, "intrinsic")) t = tsp_tryParse(p, try_intrinsic_keyword, NULL);
    if (!t) t = tsp_tsParseTypeInContext(p, false);
    jn_typeAnnotation(node) = t;
    jsp_semicolon(p);
    return jsp_finishNode(p, node, JSN_TSTypeAliasDeclaration);
}

JsNode *tsp_tsParseEnum(JsParser *p, JsNode *node, bool isConst) {
    ts_next(p);  // enum
    if (isConst) jn_set_ts(node, JS_TS_CONST, true);
    if (!tsp_isIdentToken(p)) jsp_unexpected(p, -1);
    jn_id(node) = JSP_V(p, parseIdent)(p, false);
    JsNode *body = jsp_startNode(p);
    jsp_expect(p, &jt_braceL);
    JsNodeVec members = JSP_NVEC_INIT;
    bool first = true;
    while (!jsp_eat(p, &jt_braceR)) {
        if (!first) {
            jsp_expect(p, &jt_comma);
            if (jsp_eat(p, &jt_braceR)) break;
        }
        first = false;
        JsNode *m = jsp_startNode(p);
        tsp_tsParsePropertyNameNode(p, m);  // the member's `id` is the property name slot
        if (jsp_eat(p, &jt_eq)) jn_initializer(m) = JSP_V(p, parseMaybeAssign)(p, JSP_FORINIT_NO, NULL, false);
        jsp_nvec_push(p, &members, jsp_finishNode(p, m, JSN_TSEnumMember));
    }
    jn_members(body) = jsp_list(p, &members);
    jn_body(node) = jsp_finishNode(p, body, JSN_TSEnumBody);
    return jsp_finishNode(p, node, JSN_TSEnumDeclaration);
}

JsNode *tsp_tsParseModuleBlock(JsParser *p) {
    tsp_tsBlockContext(p);
    JsNode *node = jsp_startNode(p);
    jsp_expect(p, &jt_braceL);
    JsNodeVec body = JSP_NVEC_INIT;
    jsp_enterScope(p, 0);
    while (p->type != &jt_braceR) {
        if (p->type == &jt_eof) {
            if (p->recover && p->sawErrors) break;
            jsp_unexpected(p, -1);
        }
        JsNode *stmt = jsp_parseStatementRecovering(p, NULL, true, NULL);
        if (stmt) jsp_nvec_push(p, &body, stmt);
    }
    jsp_exitScope(p);
    ts_next(p);
    jn_body_list(node) = jsp_list(p, &body);
    return jsp_finishNode(p, node, JSN_TSModuleBlock);
}

JsNode *tsp_tsParseModuleOrNamespace(JsParser *p, JsNode *node, bool nested) {
    (void)nested;
    int s = p->start;
    JsPos sl = p->startLoc;
    JsNode *id;
    if (!tsp_isIdentToken(p)) jsp_unexpected(p, -1);
    id = JSP_V(p, parseIdent)(p, false);
    while (jsp_eat(p, &jt_dot)) {
        JsNode *q = jsp_startNodeAt(p, s, sl);
        jn_left(q) = id;
        if (!tsp_isIdentOrKeywordToken(p)) jsp_unexpected(p, -1);
        jn_right(q) = JSP_V(p, parseIdent)(p, true);
        id = jsp_finishNode(p, q, JSN_TSQualifiedName);
    }
    jn_id(node) = id;
    jn_body(node) = tsp_tsParseModuleBlock(p);
    return jsp_finishNode(p, node, JSN_TSModuleDeclaration);
}

JsNode *tsp_tsParseModule(JsParser *p, JsNode *node) {
    if (tsp_isWord(p, "global")) {
        node->kind = SV_LIT("global");
        jn_set_ts(node, JS_TS_GLOBAL, true);
        jn_id(node) = JSP_V(p, parseIdent)(p, true);
        if (p->type == &jt_braceL)
            jn_body(node) = tsp_tsParseModuleBlock(p);
        else
            jsp_semicolon(p);
        return jsp_finishNode(p, node, JSN_TSModuleDeclaration);
    }
    if (tsp_isWord(p, "namespace")) {
        node->kind = SV_LIT("namespace");
        ts_next(p);
        return tsp_tsParseModuleOrNamespace(p, node, false);
    }
    node->kind = SV_LIT("module");
    ts_next(p);  // module
    if (p->type == &jt_string) {
        jn_id(node) = JSP_V(p, parseLiteral)(p);
        if (p->type == &jt_braceL)
            jn_body(node) = tsp_tsParseModuleBlock(p);
        else
            jsp_semicolon(p);
        return jsp_finishNode(p, node, JSN_TSModuleDeclaration);
    }
    return tsp_tsParseModuleOrNamespace(p, node, false);
}

// ---------------------------------------------------------------- classes

JsNode *tsp_parseClass(JsParser *p, JsNode *node, int isStatement) {
    return tsp_tsParseClassTs(p, node, isStatement != 0, NULL);
}

static bool la_next_ident_or_keyword(JsParser *p, void *ctx) {
    (void)ctx;
    ts_next(p);
    return tsp_isIdentOrKeywordToken(p);
}

typedef struct ClassMemberCtx {
    bool hasSuper;
    JsNodeVec *body;
} ClassMemberCtx;

static void try_class_member(JsParser *p, void *ctx) {
    ClassMemberCtx *c = (ClassMemberCtx *)ctx;
    JsNode *element = tsp_tsParseClassMember(p, c->hasSuper);
    if (element) jsp_nvec_push(p, c->body, element);
}

JsNode *tsp_tsParseClassTs(JsParser *p, JsNode *node, bool isStatement, TspMods *mods) {
    ts_next(p);  // class
    if (mods) {
        jn_decorators(node) = jsp_list(p, &mods->decorators);
        if (mods->abstract_) jn_set_ts(node, JS_TS_ABSTRACT, true);
    }
    // tsc: `class implements X` is a class with no name
    bool implementsClause = tsp_isWord(p, "implements") && tsp_lookAhead(p, la_next_ident_or_keyword, NULL);
    jn_id(node) = tsp_isIdentToken(p) && !implementsClause ? JSP_V(p, parseIdent)(p, false) : NULL;
    jn_typeParameters(node) = tsp_tsTryParseTypeParameters(p);
    JsNodeVec implements = JSP_NVEC_INIT;
    while (p->type == &jt__extends || tsp_isWord(p, "implements")) {
        bool isExtends = p->type == &jt__extends;
        ts_next(p);
        while (tsp_tsHeritageElementStarts(p)) {
            if (isExtends) {
                JsNode *h = tsp_tsParseHeritageExpression(p, JSN_TSInterfaceHeritage);
                if (!jn_superClass(node)) {
                    jn_superClass(node) = jn_expression(h);
                    jn_typeArguments(node) = jn_typeArguments(h);
                }
            } else {
                jsp_nvec_push(p, &implements, tsp_tsParseHeritageExpression(p, JSN_TSClassImplements));
            }
            if (!jsp_eat(p, &jt_comma)) break;
        }
    }
    jn_implements(node) = jsp_list(p, &implements);
    tsp_tsBlockContext(p);
    jsp_enterClassBody(p);
    JsNode *classBody = jsp_startNode(p);
    JsNodeVec body = JSP_NVEC_INIT;
    jsp_expect(p, &jt_braceL);
    while (p->type != &jt_braceR) {
        if (p->recover && p->sawErrors && p->type == &jt_eof) break;
        JspSnapshot snap;
        bool took = false;
        if (p->recover) {
            jsp_takeSnapshot(p, &snap);
            took = true;
        }
        ClassMemberCtx c;
        c.hasSuper = jn_superClass(node) != NULL;
        c.body = &body;
        JspErr e;
        if (!jsp_try(p, JSP_EXC_SYNTAX, try_class_member, &c, &e, NULL)) {
            if (!p->recover) jsp_throw(p, JSP_EXC_SYNTAX, &e);
            int errAt = p->start;
            jsp_recordError(p, &e);
            jsp_resync(p, &snap, errAt > e.pos ? errAt : e.pos, true, false);
        }
        if (took) jsp_releaseSnapshot(p, &snap);
    }
    ts_next(p);
    jn_body_list(classBody) = jsp_list(p, &body);
    jn_body(node) = jsp_finishNode(p, classBody, JSN_ClassBody);
    jsp_exitClassBody(p);
    return jsp_finishNode(p, node, isStatement ? JSN_ClassDeclaration : JSN_ClassExpression);
}

JsNode *tsp_tsParseClassMethodTs(JsParser *p, JsNode *method, bool isGenerator, bool isAsync, bool allowsDirectSuper) {
    jn_value(method) = JSP_V(p, parseMethod)(p, isGenerator, isAsync, allowsDirectSuper);
    return jsp_finishNode(p, method,
                          jn_has_ts(method, JS_TS_ABSTRACT) ? JSN_TSAbstractMethodDefinition : JSN_MethodDefinition);
}

static void apply_mods(const TspMods *m, JsNode *n) {
    jn_set(n, JS_FLAG_STATIC, m->static_);
    if (m->abstract_) jn_set_ts(n, JS_TS_ABSTRACT, true);
    if (m->readonly_) jn_set_ts(n, JS_TS_READONLY, true);
    if (m->override_) jn_set_ts(n, JS_TS_OVERRIDE, true);
    if (m->decl) jn_set_ts(n, JS_TS_DECLARE, true);
    if (m->access.len != 0) n->accessibility = m->access;
}

static void try_next_can_follow_modifier(JsParser *p, void *ctx) {
    *(bool *)ctx = tsp_nextTokenCanFollowModifier(p);
}

static JsNode *parse_class_member_body(JsParser *p, bool hasSuper) {
    JsNode *node = jsp_startNode(p);
    TspMods m;
    tsp_mods_init(&m);
    tsp_tsParseModifiers(p, &m, true, true, true);
    jn_decorators(node) = jsp_list(p, &m.decorators);
    apply_mods(&m, node);
    if (tsp_isWord(p, "static") && tsp_peekIs(p, &jt_braceL)) {
        ts_next(p);
        jsp_expect(p, &jt_braceL);
        JSP_V(p, parseClassStaticBlock)(p, node);
        jn_decorators(node) = empty_list();
        return node;
    }
    static const char *const kAccessors[] = {"get", "set"};
    for (size_t i = 0; i < 2; i++) {
        const char *acc = kAccessors[i];
        if (!tsp_isWord(p, acc)) continue;
        TspSave s;
        tsp_tsSave(p, &s);
        bool ok = false;
        if (!jsp_try(p, JSP_EXC_SYNTAX, try_next_can_follow_modifier, &ok, NULL, NULL)) ok = false;
        tsp_tsRestore(p, &s);
        tsp_tsRelease(p, &s);
        if (!ok) continue;
        ts_next(p);
        node->kind = sv_from_cstr(acc);
        tsp_tsParsePropertyNameNode(p, node);
        return tsp_tsParseClassMethodTs(p, node, false, false, false);
    }
    // tryParseConstructorDeclaration: `constructor` always starts one (tsc
    // reports a `constructor` property's missing `(`); "constructor" does
    // when a `(` follows.
    bool isCtorName = (p->type == &jt_name && jsp_value_is(p, "constructor")) ||
                      (p->type == &jt_string && jsp_value_is(p, "constructor") && tsp_peekIs(p, &jt_parenL));
    if (isCtorName) {
        jn_set(node, JS_FLAG_COMPUTED, false);
        jn_key(node) = p->type == &jt_string ? JSP_V(p, parseLiteral)(p) : JSP_V(p, parseIdent)(p, true);
        node->kind = SV_LIT("constructor");
        return tsp_tsParseClassMethodTs(p, node, false, false, hasSuper);
    }
    if (tsp_tsIsIndexSignature(p)) {
        tsp_tsParseIndexSignature(p, node);
        tsp_tsParseTypeMemberSemicolon(p);
        jn_decorators(node) = empty_list();
        if (m.static_) {
            jn_set(node, JS_FLAG_STATIC, false);
            jn_set_ts(node, JS_TS_STATIC, true);
        }
        return jsp_finishNode(p, node, JSN_TSIndexSignature);
    }
    if (tsp_isLiteralPropertyNameToken(p) || p->type == &jt_star || p->type == &jt_bracketL ||
        p->type == &jt_privateId) {
        bool isGenerator = jsp_eat(p, &jt_star);
        tsp_tsParsePropertyNameNode(p, node);
        if (jsp_eat(p, &jt_question)) jn_set_ts(node, JS_TS_OPTIONAL, true);
        if (isGenerator || p->type == &jt_parenL || tsp_isLt(p)) {
            node->kind = SV_LIT("method");
            return tsp_tsParseClassMethodTs(p, node, isGenerator, m.async_, false);
        }
        // property
        if (!jn_has_ts(node, JS_TS_OPTIONAL) && !tsp_hasPrecedingLineBreak(p) && p->type == &jt_prefix &&
            jsp_value_is(p, "!")) {
            ts_next(p);
            jn_set_ts(node, JS_TS_DEFINITE, true);
        }
        jn_typeAnnotation(node) = tsp_tsTryParseTypeAnnotation(p);
        if (jsp_eat(p, &jt_eq)) {
            jsp_enterScope(p, SCOPE_CLASS_FIELD_INIT | SCOPE_SUPER);
            jn_value(node) = JSP_V(p, parseMaybeAssign)(p, JSP_FORINIT_NO, NULL, false);
            jsp_exitScope(p);
        } else {
            jn_value(node) = NULL;
        }
        jsp_semicolon(p);
        JsNodeType t = m.accessor_ ? (m.abstract_ ? JSN_TSAbstractAccessorProperty : JSN_AccessorProperty)
                                   : (m.abstract_ ? JSN_TSAbstractPropertyDefinition : JSN_PropertyDefinition);
        return jsp_finishNode(p, node, t);
    }
    // modifiers with no member name after them: "Declaration expected"
    jsp_unexpected(p, -1);
}

JsNode *tsp_tsParseClassMember(JsParser *p, bool hasSuper) {
    if (jsp_eat(p, &jt_semi)) return NULL;
    JspDepthGuard guard;
    jsp_depth_enter(p, &guard);
    JsNode *r = parse_class_member_body(p, hasSuper);
    jsp_depth_leave(p, &guard);
    return r;
}

// ---------------------------------------------------------------- import / export

JsNode *tsp_tsParseModuleExportName(JsParser *p) {
    if (p->type == &jt_string) return JSP_V(p, parseLiteral)(p);
    if (!tsp_isIdentOrKeywordToken(p)) jsp_unexpected(p, -1);
    return JSP_V(p, parseIdent)(p, true);
}

static bool can_parse_name(const JsParser *p) { return tsp_isIdentOrKeywordToken(p) || p->type == &jt_string; }

// tsc: an imported binding written as a reserved word is an error
// (`import { default }`); `yield`, `await`, `let` ... are fine
static JsNode *specifier_export_name(JsParser *p, bool *localIsKeyword) {
    *localIsKeyword = p->type->keyword != NULL && p->type != &jt_name;
    return tsp_tsParseModuleExportName(p);
}

// parseImportOrExportSpecifier, with its `type` modifier rules.
JsNode *tsp_tsParseImportOrExportSpecifier(JsParser *p, bool isImport) {
    JsNode *node = jsp_startNode(p);
    bool typeOnly = false;
    JsNode *propertyName = NULL;
    bool canParseAsKeyword = true;
    bool localIsKeyword = false;
    JsNode *name = specifier_export_name(p, &localIsKeyword);
    if (name->type == JSN_Identifier && sv_eq_cstr(name->str, "type")) {
        if (tsp_isWord(p, "as")) {
            JsNode *firstAs = JSP_V(p, parseIdent)(p, true);
            if (tsp_isWord(p, "as")) {
                JsNode *secondAs = JSP_V(p, parseIdent)(p, true);
                if (can_parse_name(p)) {
                    typeOnly = true;
                    propertyName = firstAs;
                    name = specifier_export_name(p, &localIsKeyword);
                    canParseAsKeyword = false;
                } else {
                    propertyName = name;
                    name = secondAs;
                    canParseAsKeyword = false;
                }
            } else if (can_parse_name(p)) {
                propertyName = name;
                canParseAsKeyword = false;
                name = specifier_export_name(p, &localIsKeyword);
            } else {
                typeOnly = true;
                name = firstAs;
            }
        } else if (can_parse_name(p)) {
            typeOnly = true;
            name = specifier_export_name(p, &localIsKeyword);
        }
    }
    if (canParseAsKeyword && tsp_isWord(p, "as")) {
        propertyName = name;
        ts_next(p);
        name = specifier_export_name(p, &localIsKeyword);
    }
    if (isImport) {
        if (name->type != JSN_Identifier) jsp_raise(p, (int)name->ustart, SV_LIT("Unexpected token"));
        if (localIsKeyword)
            JSP_V(p, raiseRecoverable)(p, (int)name->ustart,
                                       jsp_cat(p, 3, SV_LIT("Unexpected keyword '"), name->str, SV_LIT("'")));
        jn_imported(node) = propertyName ? propertyName : name;
        jn_local(node) = name;
        if (typeOnly) jn_set_ts(node, JS_TS_TYPE_ONLY, true);
        return jsp_finishNode(p, node, JSN_ImportSpecifier);
    }
    jn_local(node) = propertyName ? propertyName : name;
    jn_exported(node) = name;
    if (typeOnly) jn_set_ts(node, JS_TS_TYPE_ONLY, true);
    return jsp_finishNode(p, node, JSN_ExportSpecifier);
}

static bool la_import_clause(JsParser *p, void *ctx) {
    (void)ctx;
    ts_next(p);
    return p->type == &jt_string || p->type == &jt_star || p->type == &jt_braceL || tsp_isIdentOrKeywordToken(p);
}

JsNode *tsp_parseImport(JsParser *p, JsNode *node) {
    // tsc: an import declaration starts `import` + string, `*`, `{` or a name
    bool clause = tsp_lookAhead(p, la_import_clause, NULL);
    if (!clause) jsp_unexpected(p, -1);
    return tsp_tsParseImportDeclaration(p, node);
}

static bool la_next_from_or_eq(JsParser *p, void *ctx) {
    (void)ctx;
    ts_next(p);
    return tsp_isWord(p, "from") || p->type == &jt_eq;
}

JsNode *tsp_tsParseImportDeclaration(JsParser *p, JsNode *node) {
    jsp_expect(p, &jt__import);
    JsNode *identifier = NULL;
    if (tsp_isIdentToken(p)) identifier = JSP_V(p, parseIdent)(p, false);
    bool typeOnly = false;
    if (identifier && sv_eq_cstr(identifier->str, "type") &&
        (!tsp_isWord(p, "from") || (tsp_isIdentToken(p) && tsp_lookAhead(p, la_next_from_or_eq, NULL))) &&
        (tsp_isIdentToken(p) || p->type == &jt_star || p->type == &jt_braceL)) {
        typeOnly = true;
        identifier = tsp_isIdentToken(p) ? JSP_V(p, parseIdent)(p, false) : NULL;
    } else if (identifier && sv_eq_cstr(identifier->str, "defer") &&
               (tsp_isWord(p, "from") ? !tsp_peekIs(p, &jt_string) : p->type != &jt_comma && p->type != &jt_eq)) {
        node->kind = SV_LIT("defer");  // `import defer * as ns from "m"` (phase)
        identifier = tsp_isIdentToken(p) ? JSP_V(p, parseIdent)(p, false) : NULL;
    }
    if (identifier && p->type != &jt_comma && !tsp_isWord(p, "from") && !sv_eq_cstr(node->kind, "defer"))
        return tsp_tsParseImportEquals(p, node, identifier, typeOnly);
    JsNodeVec specs = JSP_NVEC_INIT;
    bool hasClause = identifier || p->type == &jt_star || p->type == &jt_braceL;
    if (identifier) {
        JsNode *d = jsp_startNodeAt(p, (int)identifier->ustart, identifier->loc_start);
        jn_local(d) = identifier;
        jsp_nvec_push(p, &specs, tsp_finishAt(p, d, JSN_ImportDefaultSpecifier, identifier));
    }
    if (!identifier || jsp_eat(p, &jt_comma)) {
        if (p->type == &jt_star) {
            JsNode *ns = jsp_startNode(p);
            ts_next(p);
            jsp_expectContextual(p, "as");
            if (!tsp_isIdentToken(p)) jsp_unexpected(p, -1);
            jn_local(ns) = JSP_V(p, parseIdent)(p, false);
            jsp_nvec_push(p, &specs, jsp_finishNode(p, ns, JSN_ImportNamespaceSpecifier));
        } else if (hasClause || p->type == &jt_braceL) {
            jsp_expect(p, &jt_braceL);
            bool first = true;
            while (!jsp_eat(p, &jt_braceR)) {
                if (!first) {
                    jsp_expect(p, &jt_comma);
                    if (jsp_eat(p, &jt_braceR)) break;
                }
                first = false;
                JsNode *spec = tsp_tsParseImportOrExportSpecifier(p, true);
                jsp_nvec_push(p, &specs, spec);
            }
        }
    }
    if (hasClause) jsp_expectContextual(p, "from");
    jn_specifiers(node) = jsp_list(p, &specs);
    jn_source(node) = tsp_tsParseModuleSpecifier(p);
    jn_attributes(node) = tsp_tsParseImportAttributes(p);
    jsp_semicolon(p);
    if (typeOnly) jn_set_ts(node, JS_TS_TYPE_ONLY, true);
    return jsp_finishNode(p, node, JSN_ImportDeclaration);
}

JsNode *tsp_tsParseModuleSpecifier(JsParser *p) {
    if (p->type == &jt_string) return JSP_V(p, parseLiteral)(p);
    return JSP_V(p, parseExpression)(p, JSP_FORINIT_NO, NULL);
}

JsNodeList tsp_tsParseImportAttributes(JsParser *p) {
    if (!((p->type == &jt__with || tsp_isWord(p, "assert")) && !tsp_hasPrecedingLineBreak(p))) return empty_list();
    ts_next(p);
    jsp_expect(p, &jt_braceL);
    JsNodeVec attrs = JSP_NVEC_INIT;
    bool first = true;
    while (!jsp_eat(p, &jt_braceR)) {
        if (!first) {
            if (!jsp_eat(p, &jt_semi)) jsp_expect(p, &jt_comma);
            if (jsp_eat(p, &jt_braceR)) break;
        }
        first = false;
        JsNode *a = jsp_startNode(p);
        if (p->type == &jt_string || p->type == &jt_num)
            jn_key(a) = JSP_V(p, parseLiteral)(p);
        else if (tsp_isIdentOrKeywordToken(p))
            jn_key(a) = JSP_V(p, parseIdent)(p, true);
        else
            jsp_unexpected(p, -1);
        jsp_expect(p, &jt_colon);
        jn_value(a) = JSP_V(p, parseMaybeAssign)(p, JSP_FORINIT_NO, NULL, false);
        jsp_nvec_push(p, &attrs, jsp_finishNode(p, a, JSN_ImportAttribute));
    }
    return jsp_list(p, &attrs);
}

JsNode *tsp_tsParseImportEquals(JsParser *p, JsNode *node, JsNode *id, bool isTypeOnly) {
    jsp_expect(p, &jt_eq);
    jn_id(node) = id;
    if (tsp_isWord(p, "require") && tsp_peekIs(p, &jt_parenL)) {
        JsNode *ref = jsp_startNode(p);
        ts_next(p);
        jsp_expect(p, &jt_parenL);
        jn_expression(ref) = tsp_tsParseModuleSpecifier(p);
        jsp_expect(p, &jt_parenR);
        jn_moduleReference(node) = jsp_finishNode(p, ref, JSN_TSExternalModuleReference);
    } else {
        jn_moduleReference(node) = tsp_tsParseEntityName(p, false, false);
    }
    jsp_semicolon(p);
    if (isTypeOnly) jn_set_ts(node, JS_TS_TYPE_ONLY, true);
    return jsp_finishNode(p, node, JSN_TSImportEqualsDeclaration);
}

JsNode *tsp_parseExport(JsParser *p, JsNode *node, JspSvVec *exports) {
    return tsp_tsParseExportDeclaration(p, node, exports);
}

static bool la_next_function_same_line(JsParser *p, void *ctx) {
    (void)ctx;
    ts_next(p);
    return p->type == &jt__function && !tsp_hasPrecedingLineBreak(p);
}

static bool la_next_star_or_brace(JsParser *p, void *ctx) {
    (void)ctx;
    ts_next(p);
    return p->type == &jt_star || p->type == &jt_braceL;
}

static void export_parse_source(JsParser *p, JsNode *node) {
    jn_source(node) = tsp_tsParseModuleSpecifier(p);
    jn_attributes(node) = tsp_tsParseImportAttributes(p);
}

// At `export` when it is not a modifier: `export =`, `export default
// <expression>`, `export as namespace`, `export {...}`, `export *`.
JsNode *tsp_tsParseExportDeclaration(JsParser *p, JsNode *node, JspSvVec *exports) {
    (void)exports;
    jsp_expect(p, &jt__export);
    if (jsp_eat(p, &jt_eq)) {
        jn_expression(node) = JSP_V(p, parseMaybeAssign)(p, JSP_FORINIT_NO, NULL, false);
        jsp_semicolon(p);
        return jsp_finishNode(p, node, JSN_TSExportAssignment);
    }
    if (jsp_eat(p, &jt__default)) {
        // tsc: an expression (declarations went the modifier way)
        bool isAsync = tsp_isWord(p, "async") && tsp_lookAhead(p, la_next_function_same_line, NULL);
        if (p->type == &jt__function || isAsync || p->type == &jt__class) {
            JsNode *inner = jsp_startNode(p);
            if (p->type == &jt__class) {
                jn_declaration(node) = tsp_tsParseClassTs(p, inner, true, NULL);
            } else {
                if (isAsync) ts_next(p);
                ts_next(p);
                jn_declaration(node) = tsp_tsParseFunctionTs(p, inner, true, isAsync, true, false);
            }
        } else {
            jn_declaration(node) = JSP_V(p, parseMaybeAssign)(p, JSP_FORINIT_NO, NULL, false);
            jsp_semicolon(p);
        }
        return jsp_finishNode(p, node, JSN_ExportDefaultDeclaration);
    }
    if (tsp_isWord(p, "as")) {
        ts_next(p);
        jsp_expectContextual(p, "namespace");
        if (!tsp_isIdentToken(p)) jsp_unexpected(p, -1);
        jn_id(node) = JSP_V(p, parseIdent)(p, false);
        jsp_semicolon(p);
        return jsp_finishNode(p, node, JSN_TSNamespaceExportDeclaration);
    }
    bool typeOnly = false;
    if (tsp_isWord(p, "type") && tsp_lookAhead(p, la_next_star_or_brace, NULL)) {
        ts_next(p);
        typeOnly = true;
    }
    if (typeOnly) jn_set_ts(node, JS_TS_TYPE_ONLY, true);
    if (jsp_eat(p, &jt_star)) {
        if (tsp_isWord(p, "as")) {
            ts_next(p);
            jn_exported(node) = tsp_tsParseModuleExportName(p);
        } else {
            jn_exported(node) = NULL;
        }
        jsp_expectContextual(p, "from");
        export_parse_source(p, node);
        jsp_semicolon(p);
        return jsp_finishNode(p, node, JSN_ExportAllDeclaration);
    }
    JsNodeVec specs = JSP_NVEC_INIT;
    jsp_expect(p, &jt_braceL);
    bool first = true;
    while (!jsp_eat(p, &jt_braceR)) {
        if (!first) {
            jsp_expect(p, &jt_comma);
            if (jsp_eat(p, &jt_braceR)) break;
        }
        first = false;
        JsNode *spec = tsp_tsParseImportOrExportSpecifier(p, false);
        jsp_nvec_push(p, &specs, spec);
    }
    jn_declaration(node) = NULL;
    jn_specifiers(node) = jsp_list(p, &specs);
    jn_source(node) = NULL;
    jn_attributes(node) = empty_list();
    if (tsp_isWord(p, "from") || (p->type == &jt_string && !tsp_hasPrecedingLineBreak(p))) {
        jsp_expectContextual(p, "from");
        export_parse_source(p, node);
    }
    jsp_semicolon(p);
    return jsp_finishNode(p, node, JSN_ExportNamedDeclaration);
}
