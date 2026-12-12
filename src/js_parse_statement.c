// Port of acorn 8.15.0 (MIT): statement parsing (statement.js), lvalues
// (lval.js) and mep's error recovery. See js_parse_parser.h.

#include <stdlib.h>
#include <string.h>

#include "js_parse_parser.h"

static int imax(int a, int b) { return a > b ? a : b; }
static int imin(int a, int b) { return a < b ? a : b; }

static StrView value_view(const JsParser *p) { return str_view(&p->value); }

static StrView sv_null(void) { return sv_make(NULL, 0); }

static void push_label(JsParser *p, StrView name, int kind, int statementStart) {
    JspLabel l;
    l.name = name;
    l.kind = kind;
    l.statementStart = statementStart;
    array_push(&p->labels, l);
}

// acorn's `context + "label"` for statement contexts.
static const char *WithLabel(const char *context) {
    if (!context) return "label";
    if (strstr(context, "label")) return context;
    if (!strcmp(context, "if")) return "iflabel";
    if (!strcmp(context, "do")) return "dolabel";
    if (!strcmp(context, "while")) return "whilelabel";
    if (!strcmp(context, "for")) return "forlabel";
    if (!strcmp(context, "with")) return "withlabel";
    return "label";
}

// checkKeyName
static bool CheckKeyName(JsNode *node, const char *name) {
    if (jn_has(node, JS_FLAG_COMPUTED)) return false;
    JsNode *key = jn_key(node);
    return (key->type == JSN_Identifier && sv_eq_cstr(key->str, name)) ||
           (key->type == JSN_Literal && key->lit == JS_LIT_STRING && sv_eq_cstr(key->str2, name));
}

// isPrivateNameConflicted
static bool IsPrivateNameConflicted(JsParser *p, JspPrivateNameScope *map, JsNode *element) {
    StrView name = jn_key(element)->str;
    StrView *curr = NULL;
    for (size_t i = 0; i < map->declared.len; i++)
        if (sv_eq(map->declared.items[i].name, name)) curr = &map->declared.items[i].kind;
    StrView next = SV_LIT("true");
    if (element->type == JSN_MethodDefinition && (sv_eq_cstr(element->kind, "get") || sv_eq_cstr(element->kind, "set")))
        next = jsp_cat(p, 2, jn_has(element, JS_FLAG_STATIC) ? SV_LIT("s") : SV_LIT("i"), element->kind);
    if (curr && ((sv_eq_cstr(*curr, "iget") && sv_eq_cstr(next, "iset")) ||
                 (sv_eq_cstr(*curr, "iset") && sv_eq_cstr(next, "iget")) ||
                 (sv_eq_cstr(*curr, "sget") && sv_eq_cstr(next, "sset")) ||
                 (sv_eq_cstr(*curr, "sset") && sv_eq_cstr(next, "sget")))) {
        *curr = SV_LIT("true");
        return false;
    }
    if (!curr) {
        JspPrivateDecl d;
        d.name = name;
        d.kind = jsp_str(p, next);
        array_push(&map->declared, d);
        return false;
    }
    return true;
}

static bool StartsStatement(const JsTokenType *t, StrView value);

// ---------------------------------------------------------------- top level

static void cb_nextToken(JsParser *p, void *ctx) {
    (void)ctx;
    JSP_V(p, nextToken)(p);
}

static bool is_runaway(StrView m) {
    return sv_eq_cstr(m, "Unterminated template") || sv_eq_cstr(m, "Unterminated comment") ||
           sv_eq_cstr(m, "Unterminated JSX contents");
}

JsNode *jsp_parse(JsParser *p) {
    JsNode *node = jsp_startNode(p);
    if (!p->recover) {
        JSP_V(p, nextToken)(p);
        return jsp_parseTopLevel(p, node);
    }
    // The first token has no statement around it to recover in: skip what
    // the tokenizer rejects until it reads one.
    bool first = true;
    for (;;) {
        int before = p->pos;
        JspErr e;
        if (jsp_try(p, JSP_EXC_SYNTAX, cb_nextToken, NULL, &e, NULL)) break;
        if (first) jsp_recordError(p, &e);
        first = false;
        bool runaway = is_runaway(e.message);
        int resume = runaway ? p->inputLen : imin(p->inputLen, imax(p->start + 1, before + 1));
        JsPos lp = jsp_lineInfo(p, resume);
        p->pos = resume;
        p->curLine = (int)lp.line;
        p->lineStart = resume - (int)lp.column;
    }
    return jsp_parseTopLevel(p, node);
}

typedef struct {
    JsNode *result;
} ParseRecCtx;

static void cb_parse(JsParser *p, void *ctx) { ((ParseRecCtx *)ctx)->result = jsp_parse(p); }

JsNode *jsp_parseRecording(JsParser *p) {
    ParseRecCtx c;
    c.result = NULL;
    JspErr e;
    if (jsp_try(p, JSP_EXC_SYNTAX, cb_parse, &c, &e, NULL)) return c.result;
    jsp_recordError(p, &e);
    return NULL;
}

JsNode *jsp_parseTopLevel(JsParser *p, JsNode *node) {
    JspSvVec exports = JSP_SVVEC_INIT;
    JsNodeVec body = JSP_NVEC_INIT;
    while (p->type != &jt_eof) {
        JsNode *stmt = jsp_parseStatementRecovering(p, NULL, true, &exports);
        if (stmt) jsp_nvec_push(p, &body, stmt);
    }
    if (p->inModule && p->undefinedExports.len) {
        JspUndefinedExport *first = &p->undefinedExports.items[0];
        JspErr e;
        e.message = jsp_cat(p, 3, SV_LIT("Export '"), first->name, SV_LIT("' is not defined"));
        e.pos = (int)first->node->ustart;
        e.raisedAt = p->pos;
        if (!p->recover) jsp_throw(p, JSP_EXC_SYNTAX, &e);
        jsp_recordError(p, &e);
    }
    jn_body_list(node) = jsp_list(p, &body);
    jsp_adaptDirectivePrologue(p, &jn_body_list(node));
    JSP_V(p, next)(p, false);
    node->kind = p->sourceType == JS_SOURCE_MODULE ? SV_LIT("module") : SV_LIT("script");
    return jsp_finishNode(p, node, JSN_Program);
}

bool jsp_isLet(JsParser *p, const char *ctx) {
    if (p->ecmaVersion < 6 || !jsp_isContextual(p, "let")) return false;
    int nx = jsp_skipWhiteSpaceAt(p, p->pos);
    int nextCh = jsp_charAt(p, nx);
    if (nextCh == 91 || nextCh == 92) return true;
    if (ctx) return false;
    if (nextCh == 123 || (nextCh > 0xd7ff && nextCh < 0xdc00)) return true;
    if (js_is_identifier_start(nextCh, true)) {
        int q = nx + 1;
        while (js_is_identifier_char(nextCh = jsp_charAt(p, q), true)) ++q;
        if (nextCh == 92 || (nextCh > 0xd7ff && nextCh < 0xdc00)) return true;
        JspU16View ident = jsp_slice(p, nx, q);
        if (!jsp_u16_eq_ascii(ident, "in") && !jsp_u16_eq_ascii(ident, "instanceof")) return true;
    }
    return false;
}

bool jsp_isAsyncFunction(JsParser *p) {
    if (p->ecmaVersion < 8 || !jsp_isContextual(p, "async")) return false;
    int nx = jsp_skipWhiteSpaceAt(p, p->pos);
    if (jsp_lineBreakIn(p, p->pos, nx)) return false;
    if (!jsp_u16_eq_ascii(jsp_slice(p, nx, nx + 8), "function")) return false;
    if (nx + 8 == p->inputLen) return true;
    int after = jsp_charAt(p, nx + 8);
    return !(js_is_identifier_char(after, true) || (after > 0xd7ff && after < 0xdc00));
}

bool jsp_isUsingKeyword(JsParser *p, bool isAwaitUsing, bool isFor) {
    if (p->ecmaVersion < 17 || !jsp_isContextual(p, isAwaitUsing ? "await" : "using")) return false;
    int nx = jsp_skipWhiteSpaceAt(p, p->pos);
    if (jsp_lineBreakIn(p, p->pos, nx)) return false;
    if (isAwaitUsing) {
        int awaitEndPos = nx + 5;
        int after;
        if (!jsp_u16_eq_ascii(jsp_slice(p, nx, awaitEndPos), "using") || awaitEndPos == p->inputLen ||
            js_is_identifier_char(after = jsp_charAt(p, awaitEndPos), true) || (after > 0xd7ff && after < 0xdc00))
            return false;
        int skipEnd = jsp_skipWhiteSpaceAt(p, awaitEndPos);
        if (jsp_lineBreakIn(p, awaitEndPos, skipEnd)) return false;
    }
    if (isFor) {
        int ofEndPos = nx + 2;
        if (jsp_u16_eq_ascii(jsp_slice(p, nx, ofEndPos), "of")) {
            int after = jsp_charAt(p, ofEndPos);
            if (ofEndPos == p->inputLen || (!js_is_identifier_char(after, true) && !(after > 0xd7ff && after < 0xdc00)))
                return false;
        }
    }
    int ch = jsp_charAt(p, nx);
    return js_is_identifier_start(ch, true) || ch == 92;
}

bool jsp_isAwaitUsing(JsParser *p, bool isFor) { return jsp_isUsingKeyword(p, true, isFor); }
bool jsp_isUsing(JsParser *p, bool isFor) { return jsp_isUsingKeyword(p, false, isFor); }

static JsNode *parseStatement_body(JsParser *p, const char *ctx, bool topLevel, JspSvVec *exports) {
    const JsTokenType *starttype = p->type;
    JsNode *node = jsp_startNode(p);
    StrView kind = sv_null();
    if (jsp_isLet(p, ctx)) {
        starttype = &jt__var;
        kind = SV_LIT("let");
    }
    if (starttype == &jt__break || starttype == &jt__continue)
        return JSP_V(p, parseBreakContinueStatement)(p, node, starttype->keyword);
    if (starttype == &jt__debugger) return JSP_V(p, parseDebuggerStatement)(p, node);
    if (starttype == &jt__do) return JSP_V(p, parseDoStatement)(p, node);
    if (starttype == &jt__for) return JSP_V(p, parseForStatement)(p, node);
    if (starttype == &jt__function) {
        if ((ctx && (p->strict || (strcmp(ctx, "if") != 0 && strcmp(ctx, "label") != 0))) && p->ecmaVersion >= 6)
            jsp_unexpected(p, -1);
        return JSP_V(p, parseFunctionStatement)(p, node, false, !ctx);
    }
    if (starttype == &jt__class) {
        if (ctx) jsp_unexpected(p, -1);
        return JSP_V(p, parseClass)(p, node, 1);
    }
    if (starttype == &jt__if) return JSP_V(p, parseIfStatement)(p, node);
    if (starttype == &jt__return) return JSP_V(p, parseReturnStatement)(p, node);
    if (starttype == &jt__switch) return JSP_V(p, parseSwitchStatement)(p, node);
    if (starttype == &jt__throw) return JSP_V(p, parseThrowStatement)(p, node);
    if (starttype == &jt__try_) return JSP_V(p, parseTryStatement)(p, node);
    if (starttype == &jt__const || starttype == &jt__var) {
        if (kind.len == 0) kind = value_view(p);
        if (ctx && !sv_eq_cstr(kind, "var")) jsp_unexpected(p, -1);
        return JSP_V(p, parseVarStatement)(p, node, jsp_str(p, kind), false);
    }
    if (starttype == &jt__while) return JSP_V(p, parseWhileStatement)(p, node);
    if (starttype == &jt__with) return JSP_V(p, parseWithStatement)(p, node);
    if (starttype == &jt_braceL) return JSP_V(p, parseBlock)(p, true, node, false);
    if (starttype == &jt_semi) return JSP_V(p, parseEmptyStatement)(p, node);
    if (starttype == &jt__export || starttype == &jt__import) {
        if (p->ecmaVersion > 10 && starttype == &jt__import) {
            int nx = jsp_skipWhiteSpaceAt(p, p->pos);
            int nextCh = jsp_charAt(p, nx);
            if (nextCh == 40 || nextCh == 46)
                return JSP_V(p, parseExpressionStatement)(p, node,
                                                          JSP_V(p, parseExpression)(p, JSP_FORINIT_NO, NULL));
        }
        if (!p->allowImportExportEverywhere) {
            if (!topLevel) jsp_raise(p, p->start, SV_LIT("'import' and 'export' may only appear at the top level"));
            if (!p->inModule)
                jsp_raise(p, p->start, SV_LIT("'import' and 'export' may appear only with 'sourceType: module'"));
        }
        return starttype == &jt__import ? JSP_V(p, parseImport)(p, node) : JSP_V(p, parseExport)(p, node, exports);
    }
    if (jsp_isAsyncFunction(p)) {
        if (ctx) jsp_unexpected(p, -1);
        JSP_V(p, next)(p, false);
        return JSP_V(p, parseFunctionStatement)(p, node, true, !ctx);
    }
    const char *usingKind = jsp_isAwaitUsing(p, false) ? "await using" : jsp_isUsing(p, false) ? "using" : NULL;
    if (usingKind) {
        if (topLevel && p->sourceType == JS_SOURCE_SCRIPT)
            jsp_raise(p, p->start,
                      SV_LIT("Using declaration cannot appear in the top level when source type is `script`"));
        if (!strcmp(usingKind, "await using")) {
            if (!jsp_canAwait(p)) jsp_raise(p, p->start, SV_LIT("Await using cannot appear outside of async function"));
            JSP_V(p, next)(p, false);
        }
        JSP_V(p, next)(p, false);
        JSP_V(p, parseVar)(p, node, false, sv_from_cstr(usingKind), false);
        jsp_semicolon(p);
        return jsp_finishNode(p, node, JSN_VariableDeclaration);
    }
    StrView maybeName = jsp_tmp_str(p, value_view(p));
    JsNode *expr = JSP_V(p, parseExpression)(p, JSP_FORINIT_NO, NULL);
    if (starttype == &jt_name && expr->type == JSN_Identifier && jsp_eat(p, &jt_colon))
        return JSP_V(p, parseLabeledStatement)(p, node, maybeName, expr, ctx);
    return JSP_V(p, parseExpressionStatement)(p, node, expr);
}

JsNode *jsp_parseStatement(JsParser *p, const char *ctx, bool topLevel, JspSvVec *exports) {
    JspDepthGuard guard;
    jsp_depth_enter(p, &guard);
    JsNode *r = parseStatement_body(p, ctx, topLevel, exports);
    jsp_depth_leave(p, &guard);
    return r;
}

JsNode *jsp_parseBreakContinueStatement(JsParser *p, JsNode *node, const char *keyword) {
    bool isBreak = !strcmp(keyword, "break");
    JSP_V(p, next)(p, false);
    if (jsp_eat(p, &jt_semi) || jsp_insertSemicolon(p)) {
        jn_label(node) = NULL;
    } else if (p->type != &jt_name) {
        jsp_unexpected(p, -1);
    } else {
        jn_label(node) = JSP_V(p, parseIdent)(p, false);
        jsp_semicolon(p);
    }
    size_t i = 0;
    for (; i < p->labels.len; ++i) {
        const JspLabel *lab = &p->labels.items[i];
        if (!jn_label(node) || sv_eq(lab->name, jn_label(node)->str)) {
            if (lab->kind != 0 && (isBreak || lab->kind == 1)) break;
            if (jn_label(node) && isBreak) break;
        }
    }
    if (i == p->labels.len)
        jsp_raise(p, (int)node->ustart, jsp_cat(p, 2, SV_LIT("Unsyntactic "), sv_from_cstr(keyword)));
    return jsp_finishNode(p, node, isBreak ? JSN_BreakStatement : JSN_ContinueStatement);
}

JsNode *jsp_parseDebuggerStatement(JsParser *p, JsNode *node) {
    JSP_V(p, next)(p, false);
    jsp_semicolon(p);
    return jsp_finishNode(p, node, JSN_DebuggerStatement);
}

JsNode *jsp_parseDoStatement(JsParser *p, JsNode *node) {
    JSP_V(p, next)(p, false);
    push_label(p, sv_null(), 1, -1);
    jn_body(node) = JSP_V(p, parseStatement)(p, "do", false, NULL);
    p->labels.len--;
    jsp_expect(p, &jt__while);
    jn_test(node) = JSP_V(p, parseParenExpression)(p);
    if (p->ecmaVersion >= 6)
        jsp_eat(p, &jt_semi);
    else
        jsp_semicolon(p);
    return jsp_finishNode(p, node, JSN_DoWhileStatement);
}

JsNode *jsp_parseForStatement(JsParser *p, JsNode *node) {
    JSP_V(p, next)(p, false);
    int awaitAt = (p->ecmaVersion >= 9 && jsp_canAwait(p) && jsp_eatContextual(p, "await")) ? p->lastTokStart : -1;
    push_label(p, sv_null(), 1, -1);
    jsp_enterScope(p, 0);
    jsp_expect(p, &jt_parenL);
    if (p->type == &jt_semi) {
        if (awaitAt > -1) jsp_unexpected(p, awaitAt);
        return JSP_V(p, parseFor)(p, node, NULL);
    }
    bool let = jsp_isLet(p, NULL);
    if (p->type == &jt__var || p->type == &jt__const || let) {
        JsNode *init1 = jsp_startNode(p);
        StrView kind = let ? SV_LIT("let") : jsp_tmp_str(p, value_view(p));
        JSP_V(p, next)(p, false);
        JSP_V(p, parseVar)(p, init1, true, jsp_str(p, kind), false);
        jsp_finishNode(p, init1, JSN_VariableDeclaration);
        return JSP_V(p, parseForAfterInit)(p, node, init1, awaitAt);
    }
    bool startsWithLet = jsp_isContextual(p, "let"), isForOf = false;
    const char *usingKind = jsp_isUsing(p, true) ? "using" : jsp_isAwaitUsing(p, true) ? "await using" : NULL;
    if (usingKind) {
        JsNode *init2 = jsp_startNode(p);
        JSP_V(p, next)(p, false);
        if (!strcmp(usingKind, "await using")) JSP_V(p, next)(p, false);
        JSP_V(p, parseVar)(p, init2, true, sv_from_cstr(usingKind), false);
        jsp_finishNode(p, init2, JSN_VariableDeclaration);
        return JSP_V(p, parseForAfterInit)(p, node, init2, awaitAt);
    }
    bool hadEsc = p->containsEsc;
    JspDestructuringErrors refDE = JSP_DESTRUCTURING_INIT;
    int initPos = p->start;
    JsNode *init = awaitAt > -1 ? JSP_V(p, parseExprSubscripts)(p, &refDE, JSP_FORINIT_AWAIT)
                                : JSP_V(p, parseExpression)(p, JSP_FORINIT_YES, &refDE);
    if (p->type == &jt__in || (isForOf = p->ecmaVersion >= 6 && jsp_isContextual(p, "of"))) {
        if (awaitAt > -1) {
            if (p->type == &jt__in) jsp_unexpected(p, awaitAt);
            jn_set(node, JS_FLAG_AWAIT, true);
        } else if (isForOf && p->ecmaVersion >= 8) {
            if ((int)init->ustart == initPos && !hadEsc && init->type == JSN_Identifier &&
                sv_eq_cstr(init->str, "async"))
                jsp_unexpected(p, -1);
            else if (p->ecmaVersion >= 9)
                jn_set(node, JS_FLAG_AWAIT, false);
        }
        if (startsWithLet && isForOf)
            jsp_raise(p, (int)init->ustart, SV_LIT("The left-hand side of a for-of loop may not start with 'let'."));
        JSP_V(p, toAssignable)(p, init, false, &refDE);
        JSP_V(p, checkLValPattern)(p, init, BIND_NONE, NULL);
        return JSP_V(p, parseForIn)(p, node, init);
    }
    JSP_V(p, checkExpressionErrors)(p, &refDE, true);
    if (awaitAt > -1) jsp_unexpected(p, awaitAt);
    return JSP_V(p, parseFor)(p, node, init);
}

JsNode *jsp_parseForAfterInit(JsParser *p, JsNode *node, JsNode *init, int awaitAt) {
    if ((p->type == &jt__in || (p->ecmaVersion >= 6 && jsp_isContextual(p, "of"))) &&
        jn_declarations(init).count == 1) {
        if (p->ecmaVersion >= 9) {
            if (p->type == &jt__in) {
                if (awaitAt > -1) jsp_unexpected(p, awaitAt);
            } else {
                jn_set(node, JS_FLAG_AWAIT, awaitAt > -1);
            }
        }
        return JSP_V(p, parseForIn)(p, node, init);
    }
    if (awaitAt > -1) jsp_unexpected(p, awaitAt);
    return JSP_V(p, parseFor)(p, node, init);
}

JsNode *jsp_parseFunctionStatement(JsParser *p, JsNode *node, bool isAsync, bool declarationPosition) {
    JSP_V(p, next)(p, false);
    return JSP_V(p, parseFunction)(p, node, FUNC_STATEMENT | (declarationPosition ? 0 : FUNC_HANGING_STATEMENT),
                                   false, isAsync, JSP_FORINIT_NO);
}

JsNode *jsp_parseIfStatement(JsParser *p, JsNode *node) {
    JSP_V(p, next)(p, false);
    jn_test(node) = JSP_V(p, parseParenExpression)(p);
    jn_consequent(node) = JSP_V(p, parseStatement)(p, "if", false, NULL);
    jn_alternate(node) = jsp_eat(p, &jt__else) ? JSP_V(p, parseStatement)(p, "if", false, NULL) : NULL;
    return jsp_finishNode(p, node, JSN_IfStatement);
}

JsNode *jsp_parseReturnStatement(JsParser *p, JsNode *node) {
    if (!jsp_inFunction(p) && !p->allowReturnOutsideFunction)
        jsp_raise(p, p->start, SV_LIT("'return' outside of function"));
    JSP_V(p, next)(p, false);
    if (jsp_eat(p, &jt_semi) || jsp_insertSemicolon(p)) {
        jn_argument(node) = NULL;
    } else {
        jn_argument(node) = JSP_V(p, parseExpression)(p, JSP_FORINIT_NO, NULL);
        jsp_semicolon(p);
    }
    return jsp_finishNode(p, node, JSN_ReturnStatement);
}

static void finishCase(JsParser *p, JsNode *cur, JsNodeVec *consequent) {
    jn_consequent_list(cur) = jsp_list(p, consequent);
    consequent->len = 0;
    jsp_finishNode(p, cur, JSN_SwitchCase);
}

JsNode *jsp_parseSwitchStatement(JsParser *p, JsNode *node) {
    JSP_V(p, next)(p, false);
    jn_discriminant(node) = JSP_V(p, parseParenExpression)(p);
    JsNodeVec cases = JSP_NVEC_INIT;
    jsp_expect(p, &jt_braceL);
    push_label(p, sv_null(), 2, -1);
    jsp_enterScope(p, 0);
    JsNode *cur = NULL;
    JsNodeVec consequent = JSP_NVEC_INIT;
    bool sawDefault = false;
    while (p->type != &jt_braceR) {
        if (p->recover && p->sawErrors && p->type == &jt_eof) break;
        if (p->type == &jt__case || p->type == &jt__default) {
            bool isCase = p->type == &jt__case;
            if (cur) finishCase(p, cur, &consequent);
            jsp_nvec_push(p, &cases, cur = jsp_startNode(p));
            JSP_V(p, next)(p, false);
            if (isCase) {
                jn_test(cur) = JSP_V(p, parseExpression)(p, JSP_FORINIT_NO, NULL);
            } else {
                if (sawDefault) JSP_V(p, raiseRecoverable)(p, p->lastTokStart, SV_LIT("Multiple default clauses"));
                sawDefault = true;
                jn_test(cur) = NULL;
            }
            jsp_expect(p, &jt_colon);
        } else {
            if (!cur) jsp_unexpected(p, -1);
            JsNode *stmt = jsp_parseStatementRecovering(p, NULL, false, NULL);
            if (stmt) jsp_nvec_push(p, &consequent, stmt);
        }
    }
    jsp_exitScope(p);
    if (cur) finishCase(p, cur, &consequent);
    JSP_V(p, next)(p, false);
    p->labels.len--;
    jn_cases(node) = jsp_list(p, &cases);
    return jsp_finishNode(p, node, JSN_SwitchStatement);
}

JsNode *jsp_parseThrowStatement(JsParser *p, JsNode *node) {
    JSP_V(p, next)(p, false);
    if (jsp_lineBreakIn(p, p->lastTokEnd, p->start)) jsp_raise(p, p->lastTokEnd, SV_LIT("Illegal newline after throw"));
    jn_argument(node) = JSP_V(p, parseExpression)(p, JSP_FORINIT_NO, NULL);
    jsp_semicolon(p);
    return jsp_finishNode(p, node, JSN_ThrowStatement);
}

JsNode *jsp_parseCatchClauseParam(JsParser *p) {
    JsNode *param = JSP_V(p, parseBindingAtom)(p);
    bool simple = param->type == JSN_Identifier;
    jsp_enterScope(p, simple ? SCOPE_SIMPLE_CATCH : 0);
    JSP_V(p, checkLValPattern)(p, param, simple ? BIND_SIMPLE_CATCH : BIND_LEXICAL, NULL);
    jsp_expect(p, &jt_parenR);
    return param;
}

JsNode *jsp_parseTryStatement(JsParser *p, JsNode *node) {
    JSP_V(p, next)(p, false);
    jn_block(node) = JSP_V(p, parseBlock)(p, true, NULL, false);
    jn_handler(node) = NULL;
    if (p->type == &jt__catch) {
        JsNode *clause = jsp_startNode(p);
        JSP_V(p, next)(p, false);
        if (jsp_eat(p, &jt_parenL)) {
            jn_param(clause) = JSP_V(p, parseCatchClauseParam)(p);
        } else {
            if (p->ecmaVersion < 10) jsp_unexpected(p, -1);
            jn_param(clause) = NULL;
            jsp_enterScope(p, 0);
        }
        jn_body(clause) = JSP_V(p, parseBlock)(p, false, NULL, false);
        jsp_exitScope(p);
        jn_handler(node) = jsp_finishNode(p, clause, JSN_CatchClause);
    }
    jn_finalizer(node) = jsp_eat(p, &jt__finally_) ? JSP_V(p, parseBlock)(p, true, NULL, false) : NULL;
    if (!jn_handler(node) && !jn_finalizer(node))
        jsp_raise(p, (int)node->ustart, SV_LIT("Missing catch or finally clause"));
    return jsp_finishNode(p, node, JSN_TryStatement);
}

JsNode *jsp_parseVarStatement(JsParser *p, JsNode *node, StrView kind, bool allowMissingInitializer) {
    JSP_V(p, next)(p, false);
    JSP_V(p, parseVar)(p, node, false, kind, allowMissingInitializer);
    jsp_semicolon(p);
    return jsp_finishNode(p, node, JSN_VariableDeclaration);
}

JsNode *jsp_parseWhileStatement(JsParser *p, JsNode *node) {
    JSP_V(p, next)(p, false);
    jn_test(node) = JSP_V(p, parseParenExpression)(p);
    push_label(p, sv_null(), 1, -1);
    jn_body(node) = JSP_V(p, parseStatement)(p, "while", false, NULL);
    p->labels.len--;
    return jsp_finishNode(p, node, JSN_WhileStatement);
}

JsNode *jsp_parseWithStatement(JsParser *p, JsNode *node) {
    if (p->strict) jsp_raise(p, p->start, SV_LIT("'with' in strict mode"));
    JSP_V(p, next)(p, false);
    jn_object(node) = JSP_V(p, parseParenExpression)(p);
    jn_body(node) = JSP_V(p, parseStatement)(p, "with", false, NULL);
    return jsp_finishNode(p, node, JSN_WithStatement);
}

JsNode *jsp_parseEmptyStatement(JsParser *p, JsNode *node) {
    JSP_V(p, next)(p, false);
    return jsp_finishNode(p, node, JSN_EmptyStatement);
}

JsNode *jsp_parseLabeledStatement(JsParser *p, JsNode *node, StrView maybeName, JsNode *expr, const char *ctx) {
    for (size_t i = 0; i < p->labels.len; i++)
        if (sv_eq(p->labels.items[i].name, maybeName))
            jsp_raise(p, (int)expr->ustart, jsp_cat(p, 3, SV_LIT("Label '"), maybeName, SV_LIT("' is already declared")));
    int kind = p->type->isLoop ? 1 : p->type == &jt__switch ? 2 : 0;
    for (size_t i = p->labels.len; i-- > 0;) {
        JspLabel *label = &p->labels.items[i];
        if (label->statementStart == (int)node->ustart) {
            label->statementStart = p->start;
            label->kind = kind;
        } else {
            break;
        }
    }
    push_label(p, jsp_str(p, maybeName), kind, p->start);
    jn_body(node) = JSP_V(p, parseStatement)(p, WithLabel(ctx), false, NULL);
    p->labels.len--;
    jn_label(node) = expr;
    return jsp_finishNode(p, node, JSN_LabeledStatement);
}

JsNode *jsp_parseExpressionStatement(JsParser *p, JsNode *node, JsNode *expr) {
    jn_expression(node) = expr;
    jsp_semicolon(p);
    return jsp_finishNode(p, node, JSN_ExpressionStatement);
}

JsNode *jsp_parseBlock(JsParser *p, bool createNewLexicalScope, JsNode *node, bool exitStrict) {
    if (!node) node = jsp_startNode(p);
    JsNodeVec body = JSP_NVEC_INIT;
    // Recovery: after an error inside this block, a statement keyword that
    // starts a line at or left of the indentation of the line the `{` is on
    // closes the block (its `}` is probably what went missing).
    const int bracePos = p->start;
    int openIndent = -1;  // computed when first needed (it walks the line)
    const size_t ctxDepth = p->context.len;
    const int errorsBefore = p->sawErrors;
    bool implicitClose = false;
    jsp_expect(p, &jt_braceL);
    if (createNewLexicalScope) jsp_enterScope(p, 0);
    while (p->type != &jt_braceR) {
        if (p->recover && p->sawErrors && p->type == &jt_eof) break;
        if (p->recover && p->sawErrors > errorsBefore && jsp_lineBreakIn(p, p->lastTokEnd, p->start) &&
            StartsStatement(p->type, value_view(p))) {
            if (openIndent < 0) openIndent = jsp_lineIndentAt(p, bracePos);
            if ((int)p->startLoc.column <= openIndent) {
                implicitClose = true;
                break;
            }
        }
        JsNode *stmt = jsp_parseStatementRecovering(p, NULL, false, NULL);
        if (stmt) jsp_nvec_push(p, &body, stmt);
    }
    if (exitStrict) p->strict = false;
    if (implicitClose) {
        // Undo the `{`'s token context as its `}` would have, under what
        // the current token pushed.
        size_t keep = ctxDepth < p->context.len ? ctxDepth : p->context.len;
        size_t npushed = p->context.len - keep;
        const JsTokContext **pushed = NULL;
        if (npushed) {
            pushed = (const JsTokContext **)arena_alloc(&p->tmp, npushed * sizeof *pushed);
            memcpy(pushed, p->context.items + keep, npushed * sizeof *pushed);
        }
        p->context.len = keep;
        if (p->context.len > 1) {
            const JsTokContext *o = array_pop(&p->context);
            if (o == &jc_b_stat && p->context.len > 1 && strcmp(array_last(&p->context)->token, "function") == 0)
                p->context.len--;
        }
        for (size_t i = 0; i < npushed; i++) array_push(&p->context, pushed[i]);
    } else {
        JSP_V(p, next)(p, false);
    }
    if (createNewLexicalScope) jsp_exitScope(p);
    jn_body_list(node) = jsp_list(p, &body);
    return jsp_finishNode(p, node, JSN_BlockStatement);
}

JsNode *jsp_parseFor(JsParser *p, JsNode *node, JsNode *init) {
    jn_init(node) = init;
    jsp_expect(p, &jt_semi);
    jn_test(node) = p->type == &jt_semi ? NULL : JSP_V(p, parseExpression)(p, JSP_FORINIT_NO, NULL);
    jsp_expect(p, &jt_semi);
    jn_update(node) = p->type == &jt_parenR ? NULL : JSP_V(p, parseExpression)(p, JSP_FORINIT_NO, NULL);
    jsp_expect(p, &jt_parenR);
    jn_body(node) = JSP_V(p, parseStatement)(p, "for", false, NULL);
    jsp_exitScope(p);
    p->labels.len--;
    return jsp_finishNode(p, node, JSN_ForStatement);
}

JsNode *jsp_parseForIn(JsParser *p, JsNode *node, JsNode *init) {
    bool isForIn = p->type == &jt__in;
    JSP_V(p, next)(p, false);
    if (init->type == JSN_VariableDeclaration && jn_init(jn_declarations(init).items[0]) &&
        (!isForIn || p->ecmaVersion < 8 || p->strict || !sv_eq_cstr(init->kind, "var") ||
         jn_id(jn_declarations(init).items[0])->type != JSN_Identifier))
        jsp_raise(p, (int)init->ustart,
                  jsp_cat(p, 2, isForIn ? SV_LIT("for-in") : SV_LIT("for-of"),
                          SV_LIT(" loop variable declaration may not have an initializer")));
    jn_left(node) = init;
    jn_right(node) = isForIn ? JSP_V(p, parseExpression)(p, JSP_FORINIT_NO, NULL)
                             : JSP_V(p, parseMaybeAssign)(p, JSP_FORINIT_NO, NULL, false);
    jsp_expect(p, &jt_parenR);
    jn_body(node) = JSP_V(p, parseStatement)(p, "for", false, NULL);
    jsp_exitScope(p);
    p->labels.len--;
    return jsp_finishNode(p, node, isForIn ? JSN_ForInStatement : JSN_ForOfStatement);
}

JsNode *jsp_parseVar(JsParser *p, JsNode *node, bool isFor, StrView kind, bool allowMissingInitializer) {
    JsNodeVec decls = JSP_NVEC_INIT;
    node->kind = kind;
    for (;;) {
        JsNode *decl = jsp_startNode(p);
        JSP_V(p, parseVarId)(p, decl, kind);
        if (jsp_eat(p, &jt_eq)) {
            jn_init(decl) = JSP_V(p, parseMaybeAssign)(p, isFor ? JSP_FORINIT_YES : JSP_FORINIT_NO, NULL, false);
        } else if (!allowMissingInitializer && sv_eq_cstr(kind, "const") &&
                   !(p->type == &jt__in || (p->ecmaVersion >= 6 && jsp_isContextual(p, "of")))) {
            jsp_unexpected(p, -1);
        } else if (!allowMissingInitializer && (sv_eq_cstr(kind, "using") || sv_eq_cstr(kind, "await using")) &&
                   p->ecmaVersion >= 17 && p->type != &jt__in && !jsp_isContextual(p, "of")) {
            jsp_raise(p, p->lastTokEnd, jsp_cat(p, 3, SV_LIT("Missing initializer in "), kind, SV_LIT(" declaration")));
        } else if (!allowMissingInitializer && jn_id(decl)->type != JSN_Identifier &&
                   !(isFor && (p->type == &jt__in || jsp_isContextual(p, "of")))) {
            jsp_raise(p, p->lastTokEnd, SV_LIT("Complex binding patterns require an initialization value"));
        } else {
            jn_init(decl) = NULL;
        }
        jsp_nvec_push(p, &decls, jsp_finishNode(p, decl, JSN_VariableDeclarator));
        jn_declarations(node) = jsp_list(p, &decls);
        if (!jsp_eat(p, &jt_comma)) break;
    }
    jn_declarations(node) = jsp_list(p, &decls);
    return node;
}

void jsp_parseVarId(JsParser *p, JsNode *decl, StrView kind) {
    jn_id(decl) = sv_eq_cstr(kind, "using") || sv_eq_cstr(kind, "await using") ? JSP_V(p, parseIdent)(p, false)
                                                                               : JSP_V(p, parseBindingAtom)(p);
    JSP_V(p, checkLValPattern)(p, jn_id(decl), sv_eq_cstr(kind, "var") ? BIND_VAR : BIND_LEXICAL, NULL);
}

JsNode *jsp_parseFunction(JsParser *p, JsNode *node, int statement, bool allowExpressionBody, bool isAsync,
                          JspForInit forInit) {
    jsp_initFunction(p, node);
    if (p->ecmaVersion >= 9 || (p->ecmaVersion >= 6 && !isAsync)) {
        if (p->type == &jt_star && (statement & FUNC_HANGING_STATEMENT)) jsp_unexpected(p, -1);
        jn_set(node, JS_FLAG_GENERATOR, jsp_eat(p, &jt_star));
    }
    if (p->ecmaVersion >= 8) jn_set(node, JS_FLAG_ASYNC, isAsync);
    if (statement & FUNC_STATEMENT) {
        jn_id(node) = (statement & FUNC_NULLABLE_ID) && p->type != &jt_name ? NULL : JSP_V(p, parseIdent)(p, false);
        if (jn_id(node) && !(statement & FUNC_HANGING_STATEMENT))
            JSP_V(p, checkLValSimple)(p, jn_id(node),
                                      (p->strict || jn_has(node, JS_FLAG_GENERATOR) || jn_has(node, JS_FLAG_ASYNC))
                                          ? (jsp_treatFunctionsAsVar(p) ? BIND_VAR : BIND_LEXICAL)
                                          : BIND_FUNCTION,
                                      NULL);
    }
    int oldYieldPos = p->yieldPos, oldAwaitPos = p->awaitPos, oldAwaitIdentPos = p->awaitIdentPos;
    p->yieldPos = 0;
    p->awaitPos = 0;
    p->awaitIdentPos = 0;
    jsp_enterScope(p, SCOPE_FUNCTION | (jn_has(node, JS_FLAG_ASYNC) ? SCOPE_ASYNC : 0) |
                          (jn_has(node, JS_FLAG_GENERATOR) ? SCOPE_GENERATOR : 0));
    if (!(statement & FUNC_STATEMENT)) jn_id(node) = p->type == &jt_name ? JSP_V(p, parseIdent)(p, false) : NULL;
    JSP_V(p, parseFunctionParams)(p, node);
    JSP_V(p, parseFunctionBody)(p, node, allowExpressionBody, false, forInit);
    p->yieldPos = oldYieldPos;
    p->awaitPos = oldAwaitPos;
    p->awaitIdentPos = oldAwaitIdentPos;
    return jsp_finishNode(p, node, (statement & FUNC_STATEMENT) ? JSN_FunctionDeclaration : JSN_FunctionExpression);
}

void jsp_parseFunctionParams(JsParser *p, JsNode *node) {
    jsp_expect(p, &jt_parenL);
    JsNodeVec params = JSP_V(p, parseBindingList)(p, &jt_parenR, false, p->ecmaVersion >= 8, false);
    jn_params(node) = jsp_list(p, &params);
    JSP_V(p, checkYieldAwaitInDefaultParams)(p);
}

typedef struct {
    JsNode *node;
    JsNodeVec *body;
    bool *hadConstructor;
    size_t privateIndex;
} ClassElemCtx;

static void cb_classElement(JsParser *p, void *vctx) {
    ClassElemCtx *c = (ClassElemCtx *)vctx;
    JsNode *element = JSP_V(p, parseClassElement)(p, jn_superClass(c->node) != NULL);
    if (element) {
        jsp_nvec_push(p, c->body, element);
        if (element->type == JSN_MethodDefinition && sv_eq_cstr(element->kind, "constructor")) {
            if (*c->hadConstructor)
                JSP_V(p, raiseRecoverable)(p, (int)element->ustart, SV_LIT("Duplicate constructor in the same class"));
            *c->hadConstructor = true;
        } else if (jn_key(element) && jn_key(element)->type == JSN_PrivateIdentifier &&
                   IsPrivateNameConflicted(p, &p->privateNameStack.items[c->privateIndex], element)) {
            JSP_V(p, raiseRecoverable)(p, (int)jn_key(element)->ustart,
                                       jsp_cat(p, 3, SV_LIT("Identifier '#"), jn_key(element)->str,
                                               SV_LIT("' has already been declared")));
        }
    }
}

JsNode *jsp_parseClass(JsParser *p, JsNode *node, int isStatement) {
    JSP_V(p, next)(p, false);
    bool oldStrict = p->strict;
    p->strict = true;
    JSP_V(p, parseClassId)(p, node, isStatement);
    JSP_V(p, parseClassSuper)(p, node);
    jsp_enterClassBody(p);
    size_t privateIndex = p->privateNameStack.len - 1;
    JsNode *classBody = jsp_startNode(p);
    bool hadConstructor = false;
    JsNodeVec body = JSP_NVEC_INIT;
    jsp_expect(p, &jt_braceL);
    while (p->type != &jt_braceR) {
        if (p->recover && p->sawErrors && p->type == &jt_eof) break;
        JspSnapshot snap;
        if (p->recover) jsp_takeSnapshot(p, &snap);
        ClassElemCtx c;
        c.node = node;
        c.body = &body;
        c.hadConstructor = &hadConstructor;
        c.privateIndex = privateIndex;
        JspErr e;
        if (!jsp_try(p, JSP_EXC_SYNTAX, cb_classElement, &c, &e, NULL)) {
            if (!p->recover) jsp_throw(p, JSP_EXC_SYNTAX, &e);
            int errAt = p->start;
            jsp_recordError(p, &e);
            jsp_resync(p, &snap, imax(errAt, e.pos), true, false);
        }
        if (p->recover) jsp_releaseSnapshot(p, &snap);
    }
    p->strict = oldStrict;
    JSP_V(p, next)(p, false);
    jn_body_list(classBody) = jsp_list(p, &body);
    jn_body(node) = jsp_finishNode(p, classBody, JSN_ClassBody);
    jsp_exitClassBody(p);
    return jsp_finishNode(p, node, isStatement ? JSN_ClassDeclaration : JSN_ClassExpression);
}

static JsNode *parseClassElement_body(JsParser *p, bool constructorAllowsSuper) {
    JsNode *node = jsp_startNode(p);
    StrView keyName = sv_null();
    bool isGenerator = false, isAsync = false, isStatic = false;
    StrView kind = SV_LIT("method");
    if (jsp_eatContextual(p, "static")) {
        if (p->ecmaVersion >= 13 && jsp_eat(p, &jt_braceL)) {
            JSP_V(p, parseClassStaticBlock)(p, node);
            return node;
        }
        if (JSP_V(p, isClassElementNameStart)(p) || p->type == &jt_star)
            isStatic = true;
        else
            keyName = SV_LIT("static");
    }
    jn_set(node, JS_FLAG_STATIC, isStatic);
    if (keyName.len == 0 && p->ecmaVersion >= 8 && jsp_eatContextual(p, "async")) {
        if ((JSP_V(p, isClassElementNameStart)(p) || p->type == &jt_star) && !jsp_canInsertSemicolon(p))
            isAsync = true;
        else
            keyName = SV_LIT("async");
    }
    if (keyName.len == 0 && (p->ecmaVersion >= 9 || !isAsync) && jsp_eat(p, &jt_star)) isGenerator = true;
    if (keyName.len == 0 && !isAsync && !isGenerator) {
        StrView lastValue = jsp_tmp_str(p, value_view(p));
        if (jsp_eatContextual(p, "get") || jsp_eatContextual(p, "set")) {
            if (JSP_V(p, isClassElementNameStart)(p))
                kind = lastValue;
            else
                keyName = lastValue;
        }
    }
    if (keyName.len != 0) {
        jn_set(node, JS_FLAG_COMPUTED, false);
        JsNode *key = jsp_startNodeAt(p, p->lastTokStart, p->lastTokStartLoc);
        key->str = jsp_str(p, keyName);
        jn_key(node) = jsp_finishNode(p, key, JSN_Identifier);
    } else {
        JSP_V(p, parseClassElementName)(p, node);
    }
    if (p->ecmaVersion < 13 || p->type == &jt_parenL || !sv_eq_cstr(kind, "method") || isGenerator || isAsync) {
        bool isConstructor = !jn_has(node, JS_FLAG_STATIC) && CheckKeyName(node, "constructor");
        bool allowsDirectSuper = isConstructor && constructorAllowsSuper;
        if (isConstructor && !sv_eq_cstr(kind, "method"))
            jsp_raise(p, (int)jn_key(node)->ustart, SV_LIT("Constructor can't have get/set modifier"));
        node->kind = isConstructor              ? SV_LIT("constructor")
                     : sv_eq_cstr(kind, "get") ? SV_LIT("get")
                     : sv_eq_cstr(kind, "set") ? SV_LIT("set")
                                                : SV_LIT("method");
        JSP_V(p, parseClassMethod)(p, node, isGenerator, isAsync, allowsDirectSuper);
    } else {
        JSP_V(p, parseClassField)(p, node);
    }
    return node;
}

JsNode *jsp_parseClassElement(JsParser *p, bool constructorAllowsSuper) {
    if (jsp_eat(p, &jt_semi)) return NULL;
    JspDepthGuard guard;
    jsp_depth_enter(p, &guard);
    JsNode *r = parseClassElement_body(p, constructorAllowsSuper);
    jsp_depth_leave(p, &guard);
    return r;
}

bool jsp_isClassElementNameStart(JsParser *p) {
    return p->type == &jt_name || p->type == &jt_privateId || p->type == &jt_num || p->type == &jt_string ||
           p->type == &jt_bracketL || p->type->keyword;
}

void jsp_parseClassElementName(JsParser *p, JsNode *element) {
    if (p->type == &jt_privateId) {
        if (jsp_value_is(p, "constructor"))
            jsp_raise(p, p->start, SV_LIT("Classes can't have an element named '#constructor'"));
        jn_set(element, JS_FLAG_COMPUTED, false);
        jn_key(element) = JSP_V(p, parsePrivateIdent)(p);
    } else {
        JSP_V(p, parsePropertyName)(p, element);
    }
}

JsNode *jsp_parseClassMethod(JsParser *p, JsNode *method, bool isGenerator, bool isAsync, bool allowsDirectSuper) {
    JsNode *key = jn_key(method);
    if (sv_eq_cstr(method->kind, "constructor")) {
        if (isGenerator) jsp_raise(p, (int)key->ustart, SV_LIT("Constructor can't be a generator"));
        if (isAsync) jsp_raise(p, (int)key->ustart, SV_LIT("Constructor can't be an async method"));
    } else if (jn_has(method, JS_FLAG_STATIC) && CheckKeyName(method, "prototype")) {
        jsp_raise(p, (int)key->ustart, SV_LIT("Classes may not have a static property named prototype"));
    }
    JsNode *v = jn_value(method) = JSP_V(p, parseMethod)(p, isGenerator, isAsync, allowsDirectSuper);
    if (sv_eq_cstr(method->kind, "get") && jn_params(v).count != 0)
        JSP_V(p, raiseRecoverable)(p, (int)v->ustart, SV_LIT("getter should have no params"));
    if (sv_eq_cstr(method->kind, "set") && jn_params(v).count != 1)
        JSP_V(p, raiseRecoverable)(p, (int)v->ustart, SV_LIT("setter should have exactly one param"));
    if (sv_eq_cstr(method->kind, "set") && jn_params(v).count != 0 && jn_params(v).items[0]->type == JSN_RestElement)
        JSP_V(p, raiseRecoverable)(p, (int)jn_params(v).items[0]->ustart, SV_LIT("Setter cannot use rest params"));
    return jsp_finishNode(p, method, JSN_MethodDefinition);
}

JsNode *jsp_parseClassField(JsParser *p, JsNode *field) {
    if (CheckKeyName(field, "constructor"))
        jsp_raise(p, (int)jn_key(field)->ustart, SV_LIT("Classes can't have a field named 'constructor'"));
    else if (jn_has(field, JS_FLAG_STATIC) && CheckKeyName(field, "prototype"))
        jsp_raise(p, (int)jn_key(field)->ustart, SV_LIT("Classes can't have a static field named 'prototype'"));
    if (jsp_eat(p, &jt_eq)) {
        jsp_enterScope(p, SCOPE_CLASS_FIELD_INIT | SCOPE_SUPER);
        jn_value(field) = JSP_V(p, parseMaybeAssign)(p, JSP_FORINIT_NO, NULL, false);
        jsp_exitScope(p);
    } else {
        jn_value(field) = NULL;
    }
    jsp_semicolon(p);
    return jsp_finishNode(p, field, JSN_PropertyDefinition);
}

// The C++ moved the labels aside (std::move) for the static block; a throw
// destroyed the moved-aside vector.
typedef struct {
    JspUnwind u;
    JspLabel *items;
    size_t len, cap;
} OldLabels;

static void old_labels_unwind(JsParser *p, JspUnwind *self) {
    (void)p;
    OldLabels *o = (OldLabels *)self;
    free(o->items);
}

JsNode *jsp_parseClassStaticBlock(JsParser *p, JsNode *node) {
    JsNodeVec body = JSP_NVEC_INIT;
    OldLabels old;
    old.items = p->labels.items;
    old.len = p->labels.len;
    old.cap = p->labels.cap;
    p->labels.items = NULL;
    p->labels.len = 0;
    p->labels.cap = 0;
    jsp_unwind_push(p, &old.u, old_labels_unwind);
    jsp_enterScope(p, SCOPE_CLASS_STATIC_BLOCK | SCOPE_SUPER);
    while (p->type != &jt_braceR) {
        if (p->recover && p->sawErrors && p->type == &jt_eof) break;
        JsNode *stmt = jsp_parseStatementRecovering(p, NULL, false, NULL);
        if (stmt) jsp_nvec_push(p, &body, stmt);
    }
    JSP_V(p, next)(p, false);
    jsp_exitScope(p);
    jsp_unwind_pop(p, &old.u);
    array_free(&p->labels);
    p->labels.items = old.items;
    p->labels.len = old.len;
    p->labels.cap = old.cap;
    jn_body_list(node) = jsp_list(p, &body);
    return jsp_finishNode(p, node, JSN_StaticBlock);
}

void jsp_parseClassId(JsParser *p, JsNode *node, int isStatement) {
    if (p->type == &jt_name) {
        jn_id(node) = JSP_V(p, parseIdent)(p, false);
        if (isStatement) JSP_V(p, checkLValSimple)(p, jn_id(node), BIND_LEXICAL, NULL);
    } else {
        if (isStatement == 1) jsp_unexpected(p, -1);
        jn_id(node) = NULL;
    }
}

void jsp_parseClassSuper(JsParser *p, JsNode *node) {
    jn_superClass(node) = jsp_eat(p, &jt__extends) ? JSP_V(p, parseExprSubscripts)(p, NULL, JSP_FORINIT_NO) : NULL;
}

JspPrivateNameScope *jsp_enterClassBody(JsParser *p) { return array_push_zeroed(&p->privateNameStack, 1); }

static void private_scope_free(JspPrivateNameScope *s) {
    array_free(&s->declared);
    array_free(&s->used);
}

void jsp_truncatePrivateNames(JsParser *p, size_t depth) {
    while (p->privateNameStack.len > depth) private_scope_free(&p->privateNameStack.items[--p->privateNameStack.len]);
}

// exitClassBody's popped scope, freed when it is left or thrown through.
typedef struct {
    JspUnwind u;
    JspPrivateNameScope ref;
} PoppedPrivate;

static void popped_private_unwind(JsParser *p, JspUnwind *self) {
    (void)p;
    private_scope_free(&((PoppedPrivate *)self)->ref);
}

void jsp_exitClassBody(JsParser *p) {
    PoppedPrivate g;
    g.ref = array_pop(&p->privateNameStack);
    if (!p->checkPrivateFields) {
        private_scope_free(&g.ref);
        return;
    }
    jsp_unwind_push(p, &g.u, popped_private_unwind);
    JspPrivateNameScope *parent =
        p->privateNameStack.len == 0 ? NULL : &p->privateNameStack.items[p->privateNameStack.len - 1];
    for (size_t i = 0; i < g.ref.used.len; i++) {
        JsNode *id = g.ref.used.items[i];
        bool declared = false;
        for (size_t k = 0; k < g.ref.declared.len; k++)
            if (sv_eq(g.ref.declared.items[k].name, id->str)) declared = true;
        if (!declared) {
            if (parent)
                array_push(&parent->used, id);
            else
                JSP_V(p, raiseRecoverable)(p, (int)id->ustart,
                                           jsp_cat(p, 3, SV_LIT("Private field '#"), id->str,
                                                   SV_LIT("' must be declared in an enclosing class")));
        }
    }
    jsp_unwind_pop(p, &g.u);
    private_scope_free(&g.ref);
}

// ---------------------------------------------------------------- modules

JsNode *jsp_parseExportAllDeclaration(JsParser *p, JsNode *node, JspSvVec *exports) {
    if (p->ecmaVersion >= 11) {
        if (jsp_eatContextual(p, "as")) {
            jn_exported(node) = JSP_V(p, parseModuleExportName)(p);
            jsp_checkExportNode(p, exports, jn_exported(node), p->lastTokStart);
        } else {
            jn_exported(node) = NULL;
        }
    }
    jsp_expectContextual(p, "from");
    if (p->type != &jt_string) jsp_unexpected(p, -1);
    jn_source(node) = JSP_V(p, parseExprAtom)(p, NULL, JSP_FORINIT_NO, false);
    if (p->ecmaVersion >= 16) jn_attributes(node) = jsp_parseWithClause(p);
    jsp_semicolon(p);
    return jsp_finishNode(p, node, JSN_ExportAllDeclaration);
}

static JsNodeList empty_list(void) {
    JsNodeList l;
    l.items = NULL;
    l.count = 0;
    return l;
}

JsNode *jsp_parseExport(JsParser *p, JsNode *node, JspSvVec *exports) {
    JSP_V(p, next)(p, false);
    if (jsp_eat(p, &jt_star)) return JSP_V(p, parseExportAllDeclaration)(p, node, exports);
    if (jsp_eat(p, &jt__default)) {
        jsp_checkExport(p, exports, SV_LIT("default"), p->lastTokStart);
        jn_declaration(node) = JSP_V(p, parseExportDefaultDeclaration)(p);
        return jsp_finishNode(p, node, JSN_ExportDefaultDeclaration);
    }
    if (JSP_V(p, shouldParseExportStatement)(p)) {
        JsNode *decl = jn_declaration(node) = JSP_V(p, parseExportDeclaration)(p, node);
        if (decl->type == JSN_VariableDeclaration)
            jsp_checkVariableExport(p, exports, &jn_declarations(decl));
        else
            jsp_checkExportNode(p, exports, jn_id(decl), (int)jn_id(decl)->ustart);
        jn_specifiers(node) = empty_list();
        jn_source(node) = NULL;
        jn_attributes(node) = empty_list();
    } else {
        jn_declaration(node) = NULL;
        jn_specifiers(node) = jsp_parseExportSpecifiers(p, exports);
        if (jsp_eatContextual(p, "from")) {
            if (p->type != &jt_string) jsp_unexpected(p, -1);
            jn_source(node) = JSP_V(p, parseExprAtom)(p, NULL, JSP_FORINIT_NO, false);
            if (p->ecmaVersion >= 16) jn_attributes(node) = jsp_parseWithClause(p);
        } else {
            JsNodeList specs = jn_specifiers(node);
            for (uint32_t i = 0; i < specs.count; i++) {
                JsNode *spec = specs.items[i];
                if (jn_local(spec)->type == JSN_Literal)
                    jsp_raise(p, (int)jn_local(spec)->ustart,
                              SV_LIT("A string literal cannot be used as an exported binding without `from`."));
                JSP_V(p, checkUnreserved)(p, jn_local(spec));
                jsp_checkLocalExport(p, jn_local(spec));
            }
            jn_source(node) = NULL;
            jn_attributes(node) = empty_list();
        }
        jsp_semicolon(p);
    }
    return jsp_finishNode(p, node, JSN_ExportNamedDeclaration);
}

JsNode *jsp_parseExportDeclaration(JsParser *p, JsNode *node) {
    (void)node;
    return JSP_V(p, parseStatement)(p, NULL, false, NULL);
}

JsNode *jsp_parseExportDefaultDeclaration(JsParser *p) {
    bool isAsync = false;
    if (p->type == &jt__function || (isAsync = jsp_isAsyncFunction(p))) {
        JsNode *fNode = jsp_startNode(p);
        JSP_V(p, next)(p, false);
        if (isAsync) JSP_V(p, next)(p, false);
        return JSP_V(p, parseFunction)(p, fNode, FUNC_STATEMENT | FUNC_NULLABLE_ID, false, isAsync, JSP_FORINIT_NO);
    }
    if (p->type == &jt__class) {
        JsNode *cNode = jsp_startNode(p);
        return JSP_V(p, parseClass)(p, cNode, 2);
    }
    JsNode *declaration = JSP_V(p, parseMaybeAssign)(p, JSP_FORINIT_NO, NULL, false);
    jsp_semicolon(p);
    return declaration;
}

void jsp_checkExport(JsParser *p, JspSvVec *exports, StrView name, int pos) {
    if (!exports) return;
    if (jsp_svvec_contains(exports, name))
        JSP_V(p, raiseRecoverable)(p, pos, jsp_cat(p, 3, SV_LIT("Duplicate export '"), name, SV_LIT("'")));
    jsp_svvec_push(p, exports, name);
}

void jsp_checkExportNode(JsParser *p, JspSvVec *exports, JsNode *name, int pos) {
    if (!exports) return;
    jsp_checkExport(p, exports, name->type == JSN_Identifier ? name->str : name->str2, pos);
}

void jsp_checkPatternExport(JsParser *p, JspSvVec *exports, JsNode *pat) {
    switch (pat->type) {
    case JSN_Identifier:
        jsp_checkExportNode(p, exports, pat, (int)pat->ustart);
        break;
    case JSN_ObjectPattern:
        for (uint32_t i = 0; i < jn_properties(pat).count; i++)
            jsp_checkPatternExport(p, exports, jn_properties(pat).items[i]);
        break;
    case JSN_ArrayPattern:
        for (uint32_t i = 0; i < jn_elements(pat).count; i++)
            if (jn_elements(pat).items[i]) jsp_checkPatternExport(p, exports, jn_elements(pat).items[i]);
        break;
    case JSN_Property:
        jsp_checkPatternExport(p, exports, jn_value(pat));
        break;
    case JSN_AssignmentPattern:
        jsp_checkPatternExport(p, exports, jn_left(pat));
        break;
    case JSN_RestElement:
        jsp_checkPatternExport(p, exports, jn_argument(pat));
        break;
    default:
        break;
    }
}

void jsp_checkVariableExport(JsParser *p, JspSvVec *exports, const JsNodeList *decls) {
    if (!exports) return;
    for (uint32_t i = 0; i < decls->count; i++) jsp_checkPatternExport(p, exports, jn_id(decls->items[i]));
}

bool jsp_shouldParseExportStatement(JsParser *p) {
    const char *k = p->type->keyword;
    return (k && (!strcmp(k, "var") || !strcmp(k, "const") || !strcmp(k, "class") || !strcmp(k, "function"))) ||
           jsp_isLet(p, NULL) || jsp_isAsyncFunction(p);
}

JsNode *jsp_parseExportSpecifier(JsParser *p, JspSvVec *exports) {
    JsNode *node = jsp_startNode(p);
    jn_local(node) = JSP_V(p, parseModuleExportName)(p);
    jn_exported(node) = jsp_eatContextual(p, "as") ? JSP_V(p, parseModuleExportName)(p) : jn_local(node);
    jsp_checkExportNode(p, exports, jn_exported(node), (int)jn_exported(node)->ustart);
    return jsp_finishNode(p, node, JSN_ExportSpecifier);
}

JsNodeList jsp_parseExportSpecifiers(JsParser *p, JspSvVec *exports) {
    JsNodeVec nodes = JSP_NVEC_INIT;
    bool first = true;
    jsp_expect(p, &jt_braceL);
    while (!jsp_eat(p, &jt_braceR)) {
        if (!first) {
            jsp_expect(p, &jt_comma);
            if (jsp_afterTrailingComma(p, &jt_braceR, false)) break;
        } else {
            first = false;
        }
        jsp_nvec_push(p, &nodes, JSP_V(p, parseExportSpecifier)(p, exports));
    }
    return jsp_list(p, &nodes);
}

JsNode *jsp_parseImport(JsParser *p, JsNode *node) {
    JSP_V(p, next)(p, false);
    if (p->type == &jt_string) {
        jn_specifiers(node) = empty_list();
        jn_source(node) = JSP_V(p, parseExprAtom)(p, NULL, JSP_FORINIT_NO, false);
    } else {
        jn_specifiers(node) = jsp_parseImportSpecifiers(p);
        jsp_expectContextual(p, "from");
        if (p->type != &jt_string) jsp_unexpected(p, -1);
        jn_source(node) = JSP_V(p, parseExprAtom)(p, NULL, JSP_FORINIT_NO, false);
    }
    if (p->ecmaVersion >= 16) jn_attributes(node) = jsp_parseWithClause(p);
    jsp_semicolon(p);
    return jsp_finishNode(p, node, JSN_ImportDeclaration);
}

JsNode *jsp_parseImportSpecifier(JsParser *p) {
    JsNode *node = jsp_startNode(p);
    jn_imported(node) = JSP_V(p, parseModuleExportName)(p);
    if (jsp_eatContextual(p, "as")) {
        jn_local(node) = JSP_V(p, parseIdent)(p, false);
    } else {
        if (jn_imported(node)->type == JSN_Identifier) JSP_V(p, checkUnreserved)(p, jn_imported(node));
        jn_local(node) = jn_imported(node);
    }
    JSP_V(p, checkLValSimple)(p, jn_local(node), BIND_LEXICAL, NULL);
    return jsp_finishNode(p, node, JSN_ImportSpecifier);
}

JsNode *jsp_parseImportDefaultSpecifier(JsParser *p) {
    JsNode *node = jsp_startNode(p);
    jn_local(node) = JSP_V(p, parseIdent)(p, false);
    JSP_V(p, checkLValSimple)(p, jn_local(node), BIND_LEXICAL, NULL);
    return jsp_finishNode(p, node, JSN_ImportDefaultSpecifier);
}

JsNode *jsp_parseImportNamespaceSpecifier(JsParser *p) {
    JsNode *node = jsp_startNode(p);
    JSP_V(p, next)(p, false);
    jsp_expectContextual(p, "as");
    jn_local(node) = JSP_V(p, parseIdent)(p, false);
    JSP_V(p, checkLValSimple)(p, jn_local(node), BIND_LEXICAL, NULL);
    return jsp_finishNode(p, node, JSN_ImportNamespaceSpecifier);
}

JsNodeList jsp_parseImportSpecifiers(JsParser *p) {
    JsNodeVec nodes = JSP_NVEC_INIT;
    bool first = true;
    if (p->type == &jt_name) {
        jsp_nvec_push(p, &nodes, JSP_V(p, parseImportDefaultSpecifier)(p));
        if (!jsp_eat(p, &jt_comma)) return jsp_list(p, &nodes);
    }
    if (p->type == &jt_star) {
        jsp_nvec_push(p, &nodes, JSP_V(p, parseImportNamespaceSpecifier)(p));
        return jsp_list(p, &nodes);
    }
    jsp_expect(p, &jt_braceL);
    while (!jsp_eat(p, &jt_braceR)) {
        if (!first) {
            jsp_expect(p, &jt_comma);
            if (jsp_afterTrailingComma(p, &jt_braceR, false)) break;
        } else {
            first = false;
        }
        jsp_nvec_push(p, &nodes, JSP_V(p, parseImportSpecifier)(p));
    }
    return jsp_list(p, &nodes);
}

JsNodeList jsp_parseWithClause(JsParser *p) {
    JsNodeVec nodes = JSP_NVEC_INIT;
    if (!jsp_eat(p, &jt__with)) return jsp_list(p, &nodes);
    jsp_expect(p, &jt_braceL);
    JspSvVec attributeKeys = JSP_SVVEC_INIT;
    bool first = true;
    while (!jsp_eat(p, &jt_braceR)) {
        if (!first) {
            jsp_expect(p, &jt_comma);
            if (jsp_afterTrailingComma(p, &jt_braceR, false)) break;
        } else {
            first = false;
        }
        JsNode *attr = JSP_V(p, parseImportAttribute)(p);
        StrView keyName = jn_key(attr)->type == JSN_Identifier ? jn_key(attr)->str : jn_key(attr)->str2;
        if (jsp_svvec_contains(&attributeKeys, keyName))
            JSP_V(p, raiseRecoverable)(p, (int)jn_key(attr)->ustart,
                                       jsp_cat(p, 3, SV_LIT("Duplicate attribute key '"), keyName, SV_LIT("'")));
        jsp_svvec_push(p, &attributeKeys, keyName);
        jsp_nvec_push(p, &nodes, attr);
    }
    return jsp_list(p, &nodes);
}

JsNode *jsp_parseImportAttribute(JsParser *p) {
    JsNode *node = jsp_startNode(p);
    jn_key(node) = p->type == &jt_string ? JSP_V(p, parseExprAtom)(p, NULL, JSP_FORINIT_NO, false)
                                         : JSP_V(p, parseIdent)(p, true);
    jsp_expect(p, &jt_colon);
    if (p->type != &jt_string) jsp_unexpected(p, -1);
    jn_value(node) = JSP_V(p, parseExprAtom)(p, NULL, JSP_FORINIT_NO, false);
    return jsp_finishNode(p, node, JSN_ImportAttribute);
}

JsNode *jsp_parseModuleExportName(JsParser *p) {
    if (p->ecmaVersion >= 13 && p->type == &jt_string) {
        JsNode *stringLiteral = JSP_V(p, parseLiteral)(p);
        if (jsp_has_lone_surrogate(stringLiteral->str2))
            jsp_raise(p, (int)stringLiteral->ustart, SV_LIT("An export name cannot include a lone surrogate."));
        return stringLiteral;
    }
    return JSP_V(p, parseIdent)(p, true);
}

void jsp_adaptDirectivePrologue(JsParser *p, const JsNodeList *statements) {
    for (size_t i = 0; i < statements->count && jsp_isDirectiveCandidate(p, statements->items[i]); ++i) {
        JsNode *s = statements->items[i];
        StrView raw = jn_expression(s)->str;
        s->str = raw.len >= 2 ? sv_make(raw.ptr + 1, raw.len - 2) : sv_null();
        jn_set(s, JS_FLAG_HAS_DIRECTIVE, true);
    }
}

bool jsp_isDirectiveCandidate(JsParser *p, JsNode *statement) {
    if (!(p->ecmaVersion >= 5 && statement->type == JSN_ExpressionStatement &&
          jn_expression(statement)->type == JSN_Literal && jn_expression(statement)->lit == JS_LIT_STRING))
        return false;
    int c = jsp_charAt(p, (int)statement->ustart);
    return c == '"' || c == '\'';
}

// ---------------------------------------------------------------- lval

JsNode *jsp_toAssignable(JsParser *p, JsNode *node, bool isBinding, JspDestructuringErrors *r) {
    if (p->ecmaVersion >= 6 && node) {
        switch (node->type) {
        case JSN_Identifier:
            if (jsp_inAsync(p) && sv_eq_cstr(node->str, "await"))
                jsp_raise(p, (int)node->ustart, SV_LIT("Cannot use 'await' as identifier inside an async function"));
            break;
        case JSN_ObjectPattern:
        case JSN_ArrayPattern:
        case JSN_AssignmentPattern:
        case JSN_RestElement:
            break;
        case JSN_ObjectExpression:
            node->type = JSN_ObjectPattern;
            if (r) JSP_V(p, checkPatternErrors)(p, r, true);
            for (uint32_t i = 0; i < jn_properties(node).count; i++) {
                JsNode *prop = jn_properties(node).items[i];
                JSP_V(p, toAssignable)(p, prop, isBinding, NULL);
                if (prop->type == JSN_RestElement && (jn_argument(prop)->type == JSN_ArrayPattern ||
                                                      jn_argument(prop)->type == JSN_ObjectPattern))
                    jsp_raise(p, (int)jn_argument(prop)->ustart, SV_LIT("Unexpected token"));
            }
            break;
        case JSN_Property:
            if (!sv_eq_cstr(node->kind, "init"))
                jsp_raise(p, (int)jn_key(node)->ustart, SV_LIT("Object pattern can't contain getter or setter"));
            JSP_V(p, toAssignable)(p, jn_value(node), isBinding, NULL);
            break;
        case JSN_ArrayExpression:
            node->type = JSN_ArrayPattern;
            if (r) JSP_V(p, checkPatternErrors)(p, r, true);
            JSP_V(p, toAssignableList)(p, jn_elements(node).items, jn_elements(node).count, isBinding);
            break;
        case JSN_SpreadElement:
            node->type = JSN_RestElement;
            JSP_V(p, toAssignable)(p, jn_argument(node), isBinding, NULL);
            if (jn_argument(node)->type == JSN_AssignmentPattern)
                jsp_raise(p, (int)jn_argument(node)->ustart, SV_LIT("Rest elements cannot have a default value"));
            break;
        case JSN_AssignmentExpression:
            if (!sv_eq_cstr(node->op, "="))
                jsp_raise(p, (int)jn_left(node)->uend,
                          SV_LIT("Only '=' operator can be used for specifying default value."));
            node->type = JSN_AssignmentPattern;
            node->op = sv_null();
            JSP_V(p, toAssignable)(p, jn_left(node), isBinding, NULL);
            break;
        case JSN_ParenthesizedExpression:
            JSP_V(p, toAssignable)(p, jn_expression(node), isBinding, r);
            break;
        case JSN_ChainExpression:
            JSP_V(p, raiseRecoverable)(p, (int)node->ustart, SV_LIT("Optional chaining cannot appear in left-hand side"));
            break;
        case JSN_MemberExpression:
            if (!isBinding) break;
            jsp_raise(p, (int)node->ustart, SV_LIT("Assigning to rvalue"));
        default:
            jsp_raise(p, (int)node->ustart, SV_LIT("Assigning to rvalue"));
        }
    } else if (r) {
        JSP_V(p, checkPatternErrors)(p, r, true);
    }
    return node;
}

void jsp_toAssignableList(JsParser *p, JsNode **items, size_t n, bool isBinding) {
    for (size_t i = 0; i < n; ++i)
        if (items[i]) JSP_V(p, toAssignable)(p, items[i], isBinding, NULL);
    if (n) {
        JsNode *last = items[n - 1];
        if (p->ecmaVersion == 6 && isBinding && last && last->type == JSN_RestElement &&
            jn_argument(last)->type != JSN_Identifier)
            jsp_unexpected(p, (int)jn_argument(last)->ustart);
    }
}

JsNode *jsp_parseSpread(JsParser *p, JspDestructuringErrors *r) {
    JsNode *node = jsp_startNode(p);
    JSP_V(p, next)(p, false);
    jn_argument(node) = JSP_V(p, parseMaybeAssign)(p, JSP_FORINIT_NO, r, false);
    return jsp_finishNode(p, node, JSN_SpreadElement);
}

JsNode *jsp_parseRestBinding(JsParser *p) {
    JsNode *node = jsp_startNode(p);
    JSP_V(p, next)(p, false);
    if (p->ecmaVersion == 6 && p->type != &jt_name) jsp_unexpected(p, -1);
    jn_argument(node) = JSP_V(p, parseBindingAtom)(p);
    return jsp_finishNode(p, node, JSN_RestElement);
}

static JsNode *parseBindingAtom_body(JsParser *p) {
    if (p->ecmaVersion >= 6) {
        if (p->type == &jt_bracketL) {
            JsNode *node = jsp_startNode(p);
            JSP_V(p, next)(p, false);
            JsNodeVec elts = JSP_V(p, parseBindingList)(p, &jt_bracketR, true, true, false);
            jn_elements(node) = jsp_list(p, &elts);
            return jsp_finishNode(p, node, JSN_ArrayPattern);
        }
        if (p->type == &jt_braceL) return JSP_V(p, parseObj)(p, true, NULL);
    }
    return JSP_V(p, parseIdent)(p, false);
}

JsNode *jsp_parseBindingAtom(JsParser *p) {
    JspDepthGuard guard;
    jsp_depth_enter(p, &guard);
    JsNode *r = parseBindingAtom_body(p);
    jsp_depth_leave(p, &guard);
    return r;
}

JsNodeVec jsp_parseBindingList(JsParser *p, const JsTokenType *close, bool allowEmpty, bool allowTrailingComma,
                               bool allowModifiers) {
    JsNodeVec elts = JSP_NVEC_INIT;
    bool first = true;
    while (!jsp_eat(p, close)) {
        if (first)
            first = false;
        else
            jsp_expect(p, &jt_comma);
        if (allowEmpty && p->type == &jt_comma) {
            jsp_nvec_push(p, &elts, NULL);
        } else if (allowTrailingComma && jsp_afterTrailingComma(p, close, false)) {
            break;
        } else if (p->type == &jt_ellipsis) {
            JsNode *rest = JSP_V(p, parseRestBinding)(p);
            JSP_V(p, parseBindingListItem)(p, rest);
            jsp_nvec_push(p, &elts, rest);
            if (p->type == &jt_comma)
                JSP_V(p, raiseRecoverable)(p, p->start, SV_LIT("Comma is not permitted after the rest element"));
            jsp_expect(p, close);
            break;
        } else {
            jsp_nvec_push(p, &elts, JSP_V(p, parseAssignableListItem)(p, allowModifiers));
        }
    }
    return elts;
}

JsNode *jsp_parseAssignableListItem(JsParser *p, bool allowModifiers) {
    (void)allowModifiers;
    JsNode *elem = JSP_V(p, parseMaybeDefault)(p, p->start, p->startLoc, NULL);
    JSP_V(p, parseBindingListItem)(p, elem);
    return elem;
}

JsNode *jsp_parseBindingListItem(JsParser *p, JsNode *param) {
    (void)p;
    return param;
}

JsNode *jsp_parseMaybeDefault(JsParser *p, int startPos, JsPos sLoc, JsNode *left) {
    if (!left) left = JSP_V(p, parseBindingAtom)(p);
    if (p->ecmaVersion < 6 || !jsp_eat(p, &jt_eq)) return left;
    JsNode *node = jsp_startNodeAt(p, startPos, sLoc);
    jn_left(node) = left;
    jn_right(node) = JSP_V(p, parseMaybeAssign)(p, JSP_FORINIT_NO, NULL, false);
    return jsp_finishNode(p, node, JSN_AssignmentPattern);
}

void jsp_checkLValSimple(JsParser *p, JsNode *expr, int bindingType, JspSvVec *checkClashes) {
    bool isBind = bindingType != BIND_NONE;
    switch (expr->type) {
    case JSN_Identifier:
        if (p->strict && jsp_inList(&p->reservedWordsStrictBind, expr->str))
            JSP_V(p, raiseRecoverable)(p, (int)expr->ustart,
                                       jsp_cat(p, 3, isBind ? SV_LIT("Binding ") : SV_LIT("Assigning to "), expr->str,
                                               SV_LIT(" in strict mode")));
        if (isBind) {
            if (bindingType == BIND_LEXICAL && sv_eq_cstr(expr->str, "let"))
                JSP_V(p, raiseRecoverable)(p, (int)expr->ustart, SV_LIT("let is disallowed as a lexically bound name"));
            if (checkClashes) {
                if (jsp_svvec_contains(checkClashes, expr->str))
                    JSP_V(p, raiseRecoverable)(p, (int)expr->ustart, SV_LIT("Argument name clash"));
                jsp_svvec_push(p, checkClashes, expr->str);
            }
            if (bindingType != BIND_OUTSIDE) jsp_declareName(p, expr->str, bindingType, (int)expr->ustart);
        }
        break;
    case JSN_ChainExpression:
        JSP_V(p, raiseRecoverable)(p, (int)expr->ustart, SV_LIT("Optional chaining cannot appear in left-hand side"));
        break;
    case JSN_MemberExpression:
        if (isBind) JSP_V(p, raiseRecoverable)(p, (int)expr->ustart, SV_LIT("Binding member expression"));
        break;
    case JSN_ParenthesizedExpression:
        if (isBind) JSP_V(p, raiseRecoverable)(p, (int)expr->ustart, SV_LIT("Binding parenthesized expression"));
        JSP_V(p, checkLValSimple)(p, jn_expression(expr), bindingType, checkClashes);
        return;
    default:
        jsp_raise(p, (int)expr->ustart, isBind ? SV_LIT("Binding rvalue") : SV_LIT("Assigning to rvalue"));
    }
}

void jsp_checkLValPattern(JsParser *p, JsNode *expr, int bindingType, JspSvVec *checkClashes) {
    switch (expr->type) {
    case JSN_ObjectPattern:
        for (uint32_t i = 0; i < jn_properties(expr).count; i++)
            JSP_V(p, checkLValInnerPattern)(p, jn_properties(expr).items[i], bindingType, checkClashes);
        break;
    case JSN_ArrayPattern:
        for (uint32_t i = 0; i < jn_elements(expr).count; i++)
            if (jn_elements(expr).items[i])
                JSP_V(p, checkLValInnerPattern)(p, jn_elements(expr).items[i], bindingType, checkClashes);
        break;
    default:
        JSP_V(p, checkLValSimple)(p, expr, bindingType, checkClashes);
    }
}

void jsp_checkLValInnerPattern(JsParser *p, JsNode *expr, int bindingType, JspSvVec *checkClashes) {
    switch (expr->type) {
    case JSN_Property:
        JSP_V(p, checkLValInnerPattern)(p, jn_value(expr), bindingType, checkClashes);
        break;
    case JSN_AssignmentPattern:
        JSP_V(p, checkLValPattern)(p, jn_left(expr), bindingType, checkClashes);
        break;
    case JSN_RestElement:
        JSP_V(p, checkLValPattern)(p, jn_argument(expr), bindingType, checkClashes);
        break;
    default:
        JSP_V(p, checkLValPattern)(p, expr, bindingType, checkClashes);
    }
}

// ---------------------------------------------------------------- recovery

void jsp_recordError(JsParser *p, const JspErr *e) {
    ++p->sawErrors;
    if (p->out->errors.len >= 1000) return;
    JsError err;
    err.message = str_from(e->message);
    err.upos = (uint32_t)imax(0, e->pos);
    err.offset = js_parse_byte_offset(p->out, err.upos);
    err.loc = jsp_lineInfo(p, e->pos);
    err.raised_at = (uint32_t)imax(0, e->raisedAt);
    if (p->out->errors.len == 0) {
        p->out->has_error = true;
        p->out->first_error_offset = err.offset;
    }
    array_push(&p->out->errors, err);
}

void jsp_errors_truncate(JsParser *p, size_t n) {
    while (p->out->errors.len > n) str_free(&p->out->errors.items[--p->out->errors.len].message);
}

void jsp_takeSnapshot(JsParser *p, JspSnapshot *s) {
    s->scopeDepth = p->scopeStack.len;
    s->ctx_base = p->snap_ctx.len;
    s->ctx_len = p->context.len;
    array_reserve(&p->snap_ctx, s->ctx_base + s->ctx_len);
    if (s->ctx_len) memcpy(p->snap_ctx.items + s->ctx_base, p->context.items, s->ctx_len * sizeof *p->context.items);
    p->snap_ctx.len = s->ctx_base + s->ctx_len;
    s->labels_base = p->snap_labels.len;
    s->labels_len = p->labels.len;
    array_reserve(&p->snap_labels, s->labels_base + s->labels_len);
    if (s->labels_len)
        memcpy(p->snap_labels.items + s->labels_base, p->labels.items, s->labels_len * sizeof *p->labels.items);
    p->snap_labels.len = s->labels_base + s->labels_len;
    s->privateDepth = p->privateNameStack.len;
    s->strict = p->strict;
    s->yieldPos = p->yieldPos;
    s->awaitPos = p->awaitPos;
    s->awaitIdentPos = p->awaitIdentPos;
    s->potentialArrowAt = p->potentialArrowAt;
    s->potentialArrowInForAwait = p->potentialArrowInForAwait;
    s->inTemplateElement = p->inTemplateElement;
    s->depth = p->depth;
    s->pos = p->pos;
    s->lineStart = p->lineStart;
    s->curLine = p->curLine;
    s->start = p->start;
    s->end = p->end;
    s->lastTokStart = p->lastTokStart;
    s->lastTokEnd = p->lastTokEnd;
    s->startLoc = p->startLoc;
    s->endLoc = p->endLoc;
    s->lastTokStartLoc = p->lastTokStartLoc;
    s->lastTokEndLoc = p->lastTokEndLoc;
    s->type = p->type;
    s->value_base = p->snap_chars.len;
    s->value_len = p->value.len;
    str_append(&p->snap_chars, str_view(&p->value));
    s->exprAllowed = p->exprAllowed;
    s->containsEsc = p->containsEsc;
    s->commentCount = p->out->comments.len;
    s->tokenCount = p->out->tokens.len;
}

void jsp_restoreSnapshot(JsParser *p, const JspSnapshot *s) {
    if (p->scopeStack.len > s->scopeDepth) jsp_truncateScopes(p, s->scopeDepth);
    array_reserve(&p->context, s->ctx_len);
    if (s->ctx_len) memcpy(p->context.items, p->snap_ctx.items + s->ctx_base, s->ctx_len * sizeof *p->context.items);
    p->context.len = s->ctx_len;
    array_reserve(&p->labels, s->labels_len);
    if (s->labels_len)
        memcpy(p->labels.items, p->snap_labels.items + s->labels_base, s->labels_len * sizeof *p->labels.items);
    p->labels.len = s->labels_len;
    if (p->privateNameStack.len > s->privateDepth) jsp_truncatePrivateNames(p, s->privateDepth);
    p->strict = s->strict;
    p->yieldPos = s->yieldPos;
    p->awaitPos = s->awaitPos;
    p->awaitIdentPos = s->awaitIdentPos;
    p->potentialArrowAt = s->potentialArrowAt;
    p->potentialArrowInForAwait = s->potentialArrowInForAwait;
    p->inTemplateElement = s->inTemplateElement;
    p->depth = s->depth;
    p->pos = s->pos;
    p->lineStart = s->lineStart;
    p->curLine = s->curLine;
    p->start = s->start;
    p->end = s->end;
    p->lastTokStart = s->lastTokStart;
    p->lastTokEnd = s->lastTokEnd;
    p->startLoc = s->startLoc;
    p->endLoc = s->endLoc;
    p->lastTokStartLoc = s->lastTokStartLoc;
    p->lastTokEndLoc = s->lastTokEndLoc;
    p->type = s->type;
    str_clear(&p->value);
    str_append_n(&p->value, p->snap_chars.ptr ? p->snap_chars.ptr + s->value_base : "", s->value_len);
    p->exprAllowed = s->exprAllowed;
    p->containsEsc = s->containsEsc;
    if (p->out->comments.len > s->commentCount) p->out->comments.len = s->commentCount;
    if (p->out->tokens.len > s->tokenCount) p->out->tokens.len = s->tokenCount;
}

void jsp_releaseSnapshot(JsParser *p, const JspSnapshot *s) {
    if (p->snap_ctx.len > s->ctx_base) p->snap_ctx.len = s->ctx_base;
    if (p->snap_labels.len > s->labels_base) p->snap_labels.len = s->labels_base;
    if (p->snap_chars.len > s->value_base) str_truncate(&p->snap_chars, s->value_base);
}

typedef struct {
    const char *ctx;
    bool topLevel;
    JspSvVec *exports;
    JsNode *result;
} StmtRecCtx;

static void cb_parseStatement(JsParser *p, void *vctx) {
    StmtRecCtx *c = (StmtRecCtx *)vctx;
    c->result = JSP_V(p, parseStatement)(p, c->ctx, c->topLevel, c->exports);
}

JsNode *jsp_parseStatementRecovering(JsParser *p, const char *ctx, bool topLevel, JspSvVec *exports) {
    if (!p->recover) return JSP_V(p, parseStatement)(p, ctx, topLevel, exports);
    JspSnapshot snap;
    jsp_takeSnapshot(p, &snap);
    StmtRecCtx c;
    c.ctx = ctx;
    c.topLevel = topLevel;
    c.exports = exports;
    c.result = NULL;
    JspErr e;
    if (jsp_try(p, JSP_EXC_SYNTAX, cb_parseStatement, &c, &e, NULL)) {
        jsp_releaseSnapshot(p, &snap);
        return c.result;
    }
    int errAt = p->start;
    jsp_recordError(p, &e);
    jsp_resync(p, &snap, imax(errAt, e.pos), false, topLevel);
    jsp_releaseSnapshot(p, &snap);
    return NULL;
}

static bool StartsStatement(const JsTokenType *t, StrView value) {
    if (t == &jt__var || t == &jt__const || t == &jt__function || t == &jt__class || t == &jt__if ||
        t == &jt__for || t == &jt__while || t == &jt__do || t == &jt__return || t == &jt__switch ||
        t == &jt__try_ || t == &jt__throw || t == &jt__break || t == &jt__continue || t == &jt__import ||
        t == &jt__export || t == &jt__with || t == &jt__debugger)
        return true;
    return t == &jt_name && (sv_eq_cstr(value, "let") || sv_eq_cstr(value, "async"));
}

// resync's locals that C++ destroyed on the way out: the `Quiet` guard
// (restores quietRecoverable) and the two vectors.
typedef struct {
    JspUnwind u;
    bool oldQuiet;
    ARRAY(const JsTokContext *) base;
    ARRAY(char) brackets;
} ResyncGuard;

static void resync_cleanup(JsParser *p, ResyncGuard *g) {
    array_free(&g->brackets);
    array_free(&g->base);
    p->quietRecoverable = g->oldQuiet;
}

static void resync_unwind(JsParser *p, JspUnwind *self) { resync_cleanup(p, (ResyncGuard *)self); }

// Advance one token without acorn's checks; a token the tokenizer
// rejects is skipped a character at a time (or, if it ran to the end of
// the input looking for a terminator, to the end).
static void resync_advance(JsParser *p) {
    p->lastTokEnd = p->end;
    p->lastTokStart = p->start;
    p->lastTokEndLoc = p->endLoc;
    p->lastTokStartLoc = p->startLoc;
    for (;;) {
        int before = p->pos;
        JspErr e;
        if (jsp_try(p, JSP_EXC_SYNTAX, cb_nextToken, NULL, &e, NULL)) return;
        bool runaway = is_runaway(e.message);
        int resume = runaway ? p->inputLen : imax(p->start + 1, before + 1);
        if (resume > p->inputLen) resume = p->inputLen;
        // recompute the line position for the restart point
        JsPos lp = jsp_lineInfo(p, resume);
        p->pos = resume;
        p->curLine = (int)lp.line;
        p->lineStart = resume - (int)lp.column;
        p->inTemplateElement = false;
        if (runaway || p->context.len != 0) {
            // leave template / JSX contexts we can no longer trust
            while (p->context.len > 1 &&
                   (array_last(&p->context) == &jc_q_tmpl || array_last(&p->context) == &jc_j_expr ||
                    array_last(&p->context) == &jc_j_oTag || array_last(&p->context) == &jc_j_cTag))
                p->context.len--;
        }
        if (p->pos >= p->inputLen) {
            p->start = p->end = p->pos;
            p->startLoc = p->endLoc = jsp_curPosition(p);
            p->type = &jt_eof;
            str_clear(&p->value);
            return;
        }
    }
}

static bool brackets_has(const ResyncGuard *g, char c) {
    for (size_t i = 0; i < g->brackets.len; i++)
        if (g->brackets.items[i] == c) return true;
    return false;
}

// Erases from the last `want` to the end (if there is one).
static void brackets_close(ResyncGuard *g, char want) {
    for (size_t i = g->brackets.len; i-- > 0;) {
        if (g->brackets.items[i] == want) {
            g->brackets.len = i;
            return;
        }
    }
}

static void set_context(JsParser *p, const ResyncGuard *g) {
    array_reserve(&p->context, g->base.len);
    if (g->base.len) memcpy(p->context.items, g->base.items, g->base.len * sizeof *g->base.items);
    p->context.len = g->base.len;
}

void jsp_resync(JsParser *p, const JspSnapshot *s, int errorPos, bool inClassBody, bool topLevel) {
    (void)inClassBody;
    jsp_restoreSnapshot(p, s);
    // Errors the skipped tokens raise (regexps, numeric separators, ...)
    // are not worth reporting.
    ResyncGuard g;
    g.oldQuiet = p->quietRecoverable;
    g.base.items = NULL;
    g.base.len = g.base.cap = 0;
    g.brackets.items = NULL;
    g.brackets.len = g.brackets.cap = 0;
    jsp_unwind_push(p, &g.u, resync_unwind);
    p->quietRecoverable = true;
    const int stmtStart = s->start;
    const uint32_t stmtCol = s->startLoc.column;

    // The context the statement started in, before its first token pushed one.
    array_reserve(&g.base, s->ctx_len);
    if (s->ctx_len) memcpy(g.base.items, p->snap_ctx.items + s->ctx_base, s->ctx_len * sizeof *g.base.items);
    g.base.len = s->ctx_len;
    size_t popN = 0;
    if (s->type == &jt_braceL || s->type == &jt_parenL || s->type == &jt_backQuote || s->type == &jt__function ||
        s->type == &jt__class || s->type == &jt_dollarBraceL)
        popN = 1;
    else if (s->type == &jt_jsxTagStart)
        popN = 2;
    for (size_t i = 0; i < popN && g.base.len > 1; ++i) g.base.len--;

    bool first = true;
    int resumeAt = -1;  // re-read the token starting here
    bool resumeAfter = false;
    const JsTokenType *prevTok = NULL;
    for (;;) {
        if (p->type == &jt_eof) break;
        if (!first && p->start > stmtStart) {
            bool afterErr = p->start >= errorPos;
            bool atLineStart = jsp_lineBreakIn(p, p->lastTokEnd, p->start);
            bool hasOpenBrace = brackets_has(&g, '{');
            if (afterErr && g.brackets.len == 0 && p->type == &jt_semi) {
                resumeAt = p->start;
                resumeAfter = true;
                break;
            }
            if (p->type == &jt_braceR && !hasOpenBrace) {
                if (topLevel) {
                    resumeAt = p->start;
                    resumeAfter = true;
                } else {
                    resumeAt = p->start;
                }
                break;
            }
            if (afterErr && atLineStart) {
                uint32_t col = p->startLoc.column;
                if (g.brackets.len == 0 && (col <= stmtCol || StartsStatement(p->type, value_view(p)))) {
                    resumeAt = p->start;
                    break;
                }
                if (g.brackets.len != 0 && col <= stmtCol && StartsStatement(p->type, value_view(p))) {
                    resumeAt = p->start;
                    break;
                }
                // A word at or left of the statement's column, after a token
                // that ends an expression: brackets were lost, a new
                // statement starts here.
                if (g.brackets.len != 0 && col <= stmtCol && (p->type == &jt_name || p->type->keyword) && prevTok &&
                    !prevTok->beforeExpr) {
                    resumeAt = p->start;
                    break;
                }
                if (g.brackets.len != 0 && p->type == &jt_braceR && col < stmtCol) {
                    resumeAt = p->start;
                    break;
                }
            }
        }
        if (p->type == &jt_parenL) {
            array_push(&g.brackets, '(');
        } else if (p->type == &jt_bracketL) {
            array_push(&g.brackets, '[');
        } else if (p->type == &jt_braceL || p->type == &jt_dollarBraceL) {
            array_push(&g.brackets, '{');
        } else if (p->type == &jt_parenR || p->type == &jt_bracketR) {
            brackets_close(&g, p->type == &jt_parenR ? '(' : '[');
        } else if (p->type == &jt_braceR) {
            brackets_close(&g, '{');
        }
        first = false;
        prevTok = p->type;
        resync_advance(p);
    }

    // Reset the tokenizer to the resume point in the statement's context.
    if (resumeAt < 0) {
        // at EOF
        while (p->out->comments.len && (int)array_last(&p->out->comments).ustart >= p->pos) p->out->comments.len--;
        set_context(p, &g);
        jsp_unwind_pop(p, &g.u);
        resync_cleanup(p, &g);
        return;
    }
    JsPos rl = resumeAfter ? p->endLoc : p->startLoc;
    int rp = resumeAfter ? p->end : resumeAt;
    if (resumeAfter) {
        p->lastTokEnd = p->end;
        p->lastTokStart = p->start;
        p->lastTokEndLoc = p->endLoc;
        p->lastTokStartLoc = p->startLoc;
    }
    while (p->out->comments.len && (int)array_last(&p->out->comments).ustart >= rp) p->out->comments.len--;
    set_context(p, &g);
    p->exprAllowed = true;
    p->type = &jt_semi;
    str_clear(&p->value);
    p->containsEsc = false;
    p->inTemplateElement = false;
    p->pos = rp;
    p->curLine = (int)rl.line;
    p->lineStart = rp - (int)rl.column;
    resync_advance(p);
    jsp_unwind_pop(p, &g.u);
    resync_cleanup(p, &g);
}
