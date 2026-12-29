// Prettier 3.6.2's estree printer: language-js/print/{index,estree,
// statement,block,expression-statement,misc,literal,class,module,property,
// function}.js and main/ast-to-doc.js (mainPrint).

#include <stdlib.h>

#include "js_format_internal.h"

static uint64_t NodeKey(const JsNode *n) { return (uint64_t)(uintptr_t)n; }

// Builder shortcuts (the C++ Printer's Group/Indent/IfBreak).
static JsfDoc *Grp(JsfPrinter *pr, JsfDoc *d) { return jdoc_group(pr->a, d, false, 0); }
static JsfDoc *Ind(JsfPrinter *pr, JsfDoc *d) { return jdoc_indent(pr->a, d); }
static JsfDoc *IfB(JsfPrinter *pr, JsfDoc *b, JsfDoc *f) { return jdoc_if_break(pr->a, b, f, 0); }
static bool HasC(JsfPrinter *pr, const JsNode *n, uint32_t flags) { return jsf_HasComment(pr, n, flags, NULL, NULL); }
static JsfDoc *Dangling(JsfPrinter *pr) { return jsf_PrintDanglingComments(pr, false, NULL, NULL, K_None); }

// UnsupportedNode. A doc allocation past the budget threw BudgetExceeded in
// the C++ before this point could be reached, so that one wins.
static void SetUnsupported(JsfPrinter *pr, const JsNode *n) {
    if (pr->abort) return;
    if (pr->a->exceeded) {
        pr->abort = JSF_ABORT_BUDGET;
        return;
    }
    pr->abort = JSF_ABORT_UNSUPPORTED;
    pr->unsupported = n;
}

// ---------------------------------------------------------------- mainPrint

JsfDoc *jsf_Print(JsfPrinter *pr) { return jsf_MainPrint(pr, NULL); }

JsfDoc *jsf_PrintKey(JsfPrinter *pr, JsfKey k) {
    if (pr->abort) return NULL;
    jsf_push(pr, k);
    JsfDoc *d = jsf_MainPrint(pr, NULL);
    jsf_pop(pr);
    return d;
}

JsfDoc *jsf_PrintArgs(JsfPrinter *pr, JsfKey k, const JsfArgs *a) {
    if (pr->abort) return NULL;
    jsf_push(pr, k);
    JsfDoc *d = jsf_MainPrint(pr, a);
    jsf_pop(pr);
    return d;
}

JsfDoc *jsf_PrintAt(JsfPrinter *pr, JsfKey k, int i) {
    if (pr->abort) return NULL;
    jsf_push_at(pr, k, i);
    JsfDoc *d = jsf_MainPrint(pr, NULL);
    jsf_pop(pr);
    return d;
}

JsfParts jsf_PrintAll(JsfPrinter *pr, JsfKey k) {
    JsfParts out = {NULL, 0, 0};
    const JsNodeList *list = jsf_ListOf(jsf_node(pr), k);
    if (!list) return out;
    for (uint32_t i = 0; i < list->count && !pr->abort; i++) {
        jsf_push_at(pr, k, (int)i);
        jdoc_push(pr->a, &out, jsf_MainPrint(pr, NULL));
        jsf_pop(pr);
    }
    return out;
}

JsfDoc *jsf_MainPrint(JsfPrinter *pr, const JsfArgs *a) {
    // DocArena's budget (BudgetExceeded thrown at the allocation in the C++)
    if (pr->a->exceeded && !pr->abort) pr->abort = JSF_ABORT_BUDGET;
    if (pr->abort || pr->bailout) return NULL;
    JsNode *n = jsf_node(pr);
    if (!n) return NULL;
    if (++pr->print_calls > pr->print_limit) {
        pr->abort = JSF_ABORT_BUDGET;
        return NULL;
    }
    if (!a) {
        JsfDoc **hit = (JsfDoc **)intmap_get(&pr->cache, NodeKey(n));
        if (hit) return *hit;
    }
    JsfDoc *d = jsf_CallPluginPrint(pr, a);
    if (pr->a->exceeded && !pr->abort) pr->abort = JSF_ABORT_BUDGET;
    // an exception passed through here: nothing cached
    if (pr->abort || pr->bailout) return NULL;
    if (!a) *(JsfDoc **)intmap_put(&pr->cache, NodeKey(n), NULL) = d;
    return d;
}

JsfDoc *jsf_CallPluginPrint(JsfPrinter *pr, const JsfArgs *a) {
    JsfDoc *d = jsf_PrintNode(pr, a);
    if (pr->abort || pr->bailout) return NULL;
    if (!jsf_WillPrintOwnComments(pr)) d = jsf_PrintComments(pr, d);
    return d;
}

JsfDoc *jsf_InheritLabel(JsfPrinter *pr, JsfDoc *doc, JsfDocFn fn, void *ctx) {
    if (doc && doc->kind == JSF_DOC_LABEL) return jdoc_label(pr->a, doc->label, fn(pr, doc->contents, ctx));
    return fn(pr, doc, ctx);
}

static bool IsJsxType(uint8_t t) {
    switch (t) {
        case JSN_JSXElement:
        case JSN_JSXFragment:
        case JSN_JSXOpeningElement:
        case JSN_JSXClosingElement:
        case JSN_JSXOpeningFragment:
        case JSN_JSXClosingFragment:
        case JSN_JSXAttribute:
        case JSN_JSXSpreadAttribute:
        case JSN_JSXSpreadChild:
        case JSN_JSXIdentifier:
        case JSN_JSXNamespacedName:
        case JSN_JSXMemberExpression:
        case JSN_JSXExpressionContainer:
        case JSN_JSXEmptyExpression:
        case JSN_JSXText:
            return true;
        default:
            return false;
    }
}

static bool ShouldPrintDirectly(uint8_t t) {
    switch (t) {
        case JSN_AccessorProperty:
        case JSN_TSAbstractAccessorProperty:
        case JSN_PropertyDefinition:
        case JSN_TSAbstractPropertyDefinition:
        case JSN_MethodDefinition:
        case JSN_TSAbstractMethodDefinition:
            return true;
        default:
            return false;
    }
}

typedef struct PrintNodeCtx {
    JsfDoc *decorators;
    bool parens, semi, is_class_expression, has_decorators;
} PrintNodeCtx;

static JsfDoc *GroupDecorated(JsfPrinter *pr, JsfDoc *x, void *ctx) {
    const PrintNodeCtx *c = (const PrintNodeCtx *)ctx;
    return Grp(pr, jdoc_cat(pr->a, 2, c->decorators, x));
}

static JsfDoc *WrapNode(JsfPrinter *pr, JsfDoc *x, void *ctx) {
    const PrintNodeCtx *c = (const PrintNodeCtx *)ctx;
    JsfDoc *semi = c->semi ? jsf_S(pr, ";") : NULL;
    JsfDoc *open = c->parens ? jsf_S(pr, "(") : NULL;
    JsfDoc *mid = c->parens && c->is_class_expression && c->has_decorators
                      ? jdoc_cat(pr->a, 2, Ind(pr, jdoc_cat(pr->a, 3, pr->a->line, c->decorators, x)), pr->a->line)
                      : jdoc_cat(pr->a, 2, c->decorators, x);
    JsfDoc *close = c->parens ? jsf_S(pr, ")") : NULL;
    return jdoc_cat(pr->a, 4, semi, open, mid, close);
}

JsfDoc *jsf_PrintNode(JsfPrinter *pr, const JsfArgs *a) {
    JsNode *n = jsf_node(pr);
    JsfDoc *d;
    if (jsf_IsIgnored(pr)) {
        d = jsf_PrintIgnored(pr);
    } else if (IsJsxType(n->type)) {
        d = jsf_PrintJsx(pr);
    } else {
        d = jsf_PrintEstree(pr, a);
    }
    if (pr->abort || pr->bailout) return NULL;
    if (!d) return NULL;
    if (ShouldPrintDirectly(n->type)) return d;
    PrintNodeCtx c;
    c.has_decorators = jn_decorators(n).count != 0;
    c.decorators = jsf_PrintDecorators(pr);
    c.is_class_expression = n->type == JSN_ClassExpression;
    if (c.has_decorators && !c.is_class_expression) return jsf_InheritLabel(pr, d, GroupDecorated, &c);
    c.parens = jsf_NeedsParens(pr);
    c.semi = jsf_ShouldPrintLeadingSemicolon(pr);
    if (!c.decorators && !c.parens && !c.semi) return d;
    return jsf_InheritLabel(pr, d, WrapNode, &c);
}

// ---------------------------------------------------------------- semicolon.js

bool jsf_ShouldPrintLeadingSemicolon(JsfPrinter *pr) {
    if (pr->opts->semi) return false;
    JsNode *n = jsf_node(pr);
    JsNode *p = jsf_parent(pr);
    const JsfKey k = jsf_key(pr);
    if (n->type == JSN_ExpressionStatement && p &&
        ((k == K_body && (p->type == JSN_Program || p->type == JSN_BlockStatement || p->type == JSN_StaticBlock ||
                          p->type == JSN_TSModuleBlock)) ||
         (k == K_consequent && p->type == JSN_SwitchCase))) {
        jsf_push(pr, K_expression);
        const bool r = jsf_ExpressionNeedsAsiProtection(pr);
        jsf_pop(pr);
        return r;
    }
    return false;
}

bool jsf_ExpressionNeedsAsiProtection(JsfPrinter *pr) {
    JsNode *n = jsf_node(pr);
    switch (n->type) {
        case JSN_ParenthesizedExpression:
        case JSN_ArrayExpression:
        case JSN_ArrayPattern:
        case JSN_TemplateLiteral:
        case JSN_TemplateElement:
            return true;
        case JSN_ArrowFunctionExpression:
            if (!(!pr->opts->arrow_parens_always && jsf_CanPrintParamsWithoutParens(pr, n))) return true;
            break;
        case JSN_UnaryExpression:
            if (jn_has(n, JS_FLAG_PREFIX) && (sv_eq_cstr(n->op, "+") || sv_eq_cstr(n->op, "-"))) return true;
            break;
        case JSN_Literal:
            if (jsf_IsRegExpLiteral(n)) return true;
            break;
        default:
            if (jsf_IsJsxElement(n)) return true;
    }
    if (jsf_NeedsParens(pr)) return true;
    if (!jsf_HasNakedLeftSide(n)) return false;
    int idx = -1;
    const JsfKey k = jsf_GetLeftSideKey(n, &idx);
    if (k == K_None) return false;
    if (idx >= 0) {
        jsf_push_at(pr, k, idx);
    } else {
        jsf_push(pr, k);
    }
    const bool r = jsf_ExpressionNeedsAsiProtection(pr);
    jsf_pop(pr);
    return r;
}

// ---------------------------------------------------------------- misc.js

JsfDoc *jsf_PrintOptionalToken(JsfPrinter *pr) {
    JsNode *n = jsf_node(pr);
    const bool optional = (n->type == JSN_CallExpression || n->type == JSN_MemberExpression)
                              ? jn_has(n, JS_FLAG_OPTIONAL)
                              : jn_has_ts(n, JS_TS_OPTIONAL);
    if (!optional) return NULL;
    if (n->type == JSN_Identifier && jsf_key(pr) == K_key) return NULL;
    if (jsf_IsCallExpression(n) || (jsf_IsMemberExpression(n) && jn_has(n, JS_FLAG_COMPUTED))) {
        return jsf_S(pr, "?.");
    }
    return jsf_S(pr, "?");
}

JsfDoc *jsf_PrintDefiniteToken(JsfPrinter *pr) {
    JsNode *n = jsf_node(pr);
    if (jn_has_ts(n, JS_TS_DEFINITE)) return jsf_S(pr, "!");
    JsNode *p = jsf_parent(pr);
    if (jsf_key(pr) == K_id && jsf_Is(p, JSN_VariableDeclarator) && jn_has_ts(p, JS_TS_DEFINITE)) {
        return jsf_S(pr, "!");
    }
    return NULL;
}

JsfDoc *jsf_PrintDeclareToken(JsfPrinter *pr) {
    return jn_has_ts(jsf_node(pr), JS_TS_DECLARE) ? jsf_S(pr, "declare ") : NULL;
}

JsfDoc *jsf_PrintAbstractToken(JsfPrinter *pr) {
    JsNode *n = jsf_node(pr);
    return jn_has_ts(n, JS_TS_ABSTRACT) || n->type == JSN_TSAbstractMethodDefinition ||
                   n->type == JSN_TSAbstractPropertyDefinition || n->type == JSN_TSAbstractAccessorProperty
               ? jsf_S(pr, "abstract ")
               : NULL;
}

JsfDoc *jsf_PrintAccessibilityToken(JsfPrinter *pr) {
    JsNode *n = jsf_node(pr);
    if (n->accessibility.len == 0) return NULL;
    JsfDoc *acc = jsf_Sv(pr, n->accessibility);
    return jdoc_cat(pr->a, 2, acc, jsf_S(pr, " "));
}

JsfDoc *jsf_PrintFunctionTypeParameters(JsfPrinter *pr) {
    JsNode *n = jsf_node(pr);
    if (jn_typeArguments(n)) return jsf_PrintKey(pr, K_typeArguments);
    if (jn_typeParameters(n)) return jsf_PrintKey(pr, K_typeParameters);
    return NULL;
}

JsfDoc *jsf_AdjustClause(JsfPrinter *pr, const JsNode *n, JsfDoc *clause, bool force_space) {
    if (n->type == JSN_EmptyStatement) return jsf_S(pr, ";");
    if (n->type == JSN_BlockStatement || force_space) return jdoc_cat(pr->a, 2, jsf_S(pr, " "), clause);
    return Ind(pr, jdoc_cat(pr->a, 2, pr->a->line, clause));
}

// ---------------------------------------------------------------- literal.js

static char PreferredQuote(StrView text, bool prefer_single) {
    const char preferred = prefer_single ? '\'' : '"';
    const char alternate = prefer_single ? '"' : '\'';
    size_t pc = 0, ac = 0;
    for (size_t i = 0; i < text.len; i++) {
        const char c = text.ptr[i];
        if (c == preferred) {
            pc++;
        } else if (c == alternate) {
            ac++;
        }
    }
    return pc > ac ? alternate : preferred;
}

static void MakeString(Str *out, StrView raw, char enclosing) {
    const char other = enclosing == '"' ? '\'' : '"';
    str_reserve(out, raw.len + 2);
    str_push(out, enclosing);
    for (size_t i = 0; i < raw.len; i++) {
        const char c = raw.ptr[i];
        if (c == '\\' && i + 1 < raw.len) {
            const char e = raw.ptr[i + 1];
            if (e == other) {
                str_push(out, e);
            } else {
                str_push(out, '\\');
                str_push(out, e);
            }
            i++;
            continue;
        }
        if (c == enclosing) {
            str_push(out, '\\');
            str_push(out, c);
            continue;
        }
        str_push(out, c);
    }
    str_push(out, enclosing);
}

// PrintString into `out` (a string literal's raw text, quotes included).
static void PrintStringInto(const JsfPrinter *pr, StrView raw, Str *out) {
    // raw.substr(1, raw.size() - 2): a string literal's raw is at least its two quotes
    const StrView content = sv_sub(raw, 1, raw.len - 2);
    const char enclosing = PreferredQuote(content, pr->opts->single_quote);
    if (raw.len > 0 && raw.ptr[0] == enclosing) {
        str_append(out, raw);
        return;
    }
    MakeString(out, content, enclosing);
}

StrView jsf_PrintString(JsfPrinter *pr, StrView raw) {
    Str s = STR_INIT;
    PrintStringInto(pr, raw, &s);
    const StrView r = jsf_strdup(pr, str_view(&s));
    str_free(&s);
    return r;
}

bool jsf_IsDirectiveLiteral(const JsfPrinter *pr) {
    if (jsf_key(pr) != K_expression) return false;
    JsNode *p = jsf_parent(pr);
    return p && p->type == JSN_ExpressionStatement && jn_has(p, JS_FLAG_HAS_DIRECTIVE);
}

JsfDoc *jsf_PrintLiteral(JsfPrinter *pr) {
    JsNode *n = jsf_node(pr);
    switch (n->lit) {
        case JS_LIT_REGEXP: {
            Str flags = str_from(n->str3);
            // std::sort over chars (insertion sort: equal chars are indistinguishable)
            for (size_t i = 1; i < flags.len; i++) {
                const char c = flags.ptr[i];
                size_t j = i;
                while (j > 0 && flags.ptr[j - 1] > c) {
                    flags.ptr[j] = flags.ptr[j - 1];
                    j--;
                }
                flags.ptr[j] = c;
            }
            const StrView s = jsf_cat(pr, 4, SV_LIT("/"), n->str2, SV_LIT("/"), str_view(&flags));
            str_free(&flags);
            return jdoc_str(pr->a, s);
        }
        case JS_LIT_BIGINT: {
            Str s = str_from(jsf_Raw(n));
            str_ascii_lower(&s);
            JsfDoc *d = jdoc_own(pr->a, str_view(&s));
            str_free(&s);
            return d;
        }
        case JS_LIT_NUMBER:
            return jdoc_str(pr->a, jsf_PrintNumber(pr, jsf_Raw(n)));
        case JS_LIT_STRING: {
            const StrView raw = jsf_Raw(n);
            if (jsf_IsDirectiveLiteral(pr)) {
                const StrView content = sv_sub(raw, 1, raw.len - 2);
                if (sv_find_char(content, '"', 0) != SV_NPOS || sv_find_char(content, '\'', 0) != SV_NPOS) {
                    return jsf_Sv(pr, raw);
                }
                StrView q = pr->opts->single_quote ? SV_LIT("'") : SV_LIT("\"");
                return jdoc_str(pr->a, jsf_cat(pr, 3, q, content, q));
            }
            Str s = STR_INIT;
            PrintStringInto(pr, raw, &s);
            if (sv_eq(str_view(&s), raw)) {
                str_free(&s);
                return jdoc_replace_end_of_line(pr->a, raw);
            }
            JsfDoc *own = jdoc_own(pr->a, str_view(&s));
            str_free(&s);
            return jdoc_replace_end_of_line(pr->a, own->str);
        }
        case JS_LIT_NULL:
            return jsf_S(pr, "null");
        case JS_LIT_BOOL:
            return jsf_S(pr, jn_has(n, JS_FLAG_BOOL_VALUE) ? "true" : "false");
        default:
            return jsf_Sv(pr, jsf_Raw(n));
    }
}

// ---------------------------------------------------------------- statement.js, block.js

JsfDoc *jsf_PrintStatementSequence(JsfPrinter *pr, JsfKey k) {
    const JsNodeList *list = jsf_ListOf(jsf_node(pr), k);
    JsfParts parts = {NULL, 0, 0};
    if (!list) return jdoc_cat_parts(pr->a, &parts);
    JsNode *last = NULL;
    for (uint32_t i = list->count; i-- > 0;) {
        if (list->items[i]->type != JSN_EmptyStatement) {
            last = list->items[i];
            break;
        }
    }
    for (uint32_t i = 0; i < list->count; i++) {
        jsf_push_at(pr, k, (int)i);
        JsNode *s = jsf_node(pr);
        if (s->type != JSN_EmptyStatement) {
            jdoc_push(pr->a, &parts, jsf_Print(pr));
            if (s != last) {
                jdoc_push(pr->a, &parts, pr->a->hardline);
                if (jsf_IsNextLineEmpty(pr, s)) jdoc_push(pr->a, &parts, pr->a->hardline);
            }
        }
        jsf_pop(pr);
    }
    return jdoc_cat_parts(pr->a, &parts);
}

JsfDoc *jsf_PrintBlockBody(JsfPrinter *pr) {
    JsNode *n = jsf_node(pr);
    bool has_body = false;
    for (uint32_t i = 0; i < jn_body_list(n).count; i++) {
        if (jn_body_list(n).items[i]->type != JSN_EmptyStatement) {
            has_body = true;
            break;
        }
    }
    const bool has_dangling = HasC(pr, n, JSF_C_DANGLING);
    if (!has_body && !has_dangling) return NULL;
    JsfParts parts = {NULL, 0, 0};
    if (has_body) jdoc_push(pr->a, &parts, jsf_PrintStatementSequence(pr, K_body));
    if (has_dangling) jdoc_push(pr->a, &parts, Dangling(pr));
    return jdoc_cat_parts(pr->a, &parts);
}

JsfDoc *jsf_PrintBlock(JsfPrinter *pr) {
    JsNode *n = jsf_node(pr);
    JsfDoc *body = jsf_PrintBlockBody(pr);
    if (n->type == JSN_Program) return body ? jdoc_cat(pr->a, 2, body, pr->a->hardline) : NULL;
    JsfParts parts = {NULL, 0, 0};
    if (n->type == JSN_StaticBlock) jdoc_push(pr->a, &parts, jsf_S(pr, "static "));
    jdoc_push(pr->a, &parts, jsf_S(pr, "{"));
    if (body) {
        jdoc_push(pr->a, &parts, Ind(pr, jdoc_cat(pr->a, 2, pr->a->hardline, body)));
        jdoc_push(pr->a, &parts, pr->a->hardline);
    } else {
        JsNode *p = jsf_parent(pr);
        JsNode *gp = jsf_grandparent(pr);
        if (!(p->type == JSN_ArrowFunctionExpression || p->type == JSN_FunctionExpression ||
              p->type == JSN_FunctionDeclaration || p->type == JSN_ForStatement || p->type == JSN_WhileStatement ||
              p->type == JSN_DoWhileStatement || (p->type == JSN_CatchClause && !jn_finalizer(gp)) ||
              p->type == JSN_TSModuleDeclaration || n->type == JSN_StaticBlock)) {
            jdoc_push(pr->a, &parts, pr->a->hardline);
        }
    }
    jdoc_push(pr->a, &parts, jsf_S(pr, "}"));
    return jdoc_cat_parts(pr->a, &parts);
}

JsfDoc *jsf_PrintExpressionStatement(JsfPrinter *pr) {
    JsfDoc *e = jsf_PrintKey(pr, K_expression);
    return pr->opts->semi ? jdoc_cat(pr->a, 2, e, jsf_S(pr, ";")) : jdoc_cat(pr->a, 1, e);
}

// ---------------------------------------------------------------- estree.js

// Group(Cat({Indent(Cat({softline(), doc})), softline()}))
static JsfDoc *GroupIndentSoft(JsfPrinter *pr, JsfDoc *d) {
    return Grp(pr, jdoc_cat(pr->a, 2, Ind(pr, jdoc_cat(pr->a, 2, pr->a->softline, d)), pr->a->softline));
}

JsfDoc *jsf_PrintEstree(JsfPrinter *pr, const JsfArgs *a) {
    JsNode *n = jsf_node(pr);
    if (n->type == JSN_Literal) return jsf_PrintLiteral(pr);
    JsfDoc *semi = pr->opts->semi ? jsf_S(pr, ";") : NULL;
    switch (n->type) {
        case JSN_EmptyStatement:
            return NULL;
        case JSN_ExpressionStatement:
            return jsf_PrintExpressionStatement(pr);
        case JSN_ChainExpression:
            return jsf_PrintKey(pr, K_expression);
        case JSN_ParenthesizedExpression: {
            JsNode *e = jn_expression(n);
            if (!HasC(pr, e, 0) && (jsf_IsObjectExpression(e) || jsf_IsArrayExpression(e))) {
                JsfDoc *open = jsf_S(pr, "(");
                JsfDoc *ex = jsf_PrintKey(pr, K_expression);
                return jdoc_cat(pr->a, 3, open, ex, jsf_S(pr, ")"));
            }
            JsfDoc *open = jsf_S(pr, "(");
            JsfDoc *ex = jsf_PrintKey(pr, K_expression);
            return Grp(pr, jdoc_cat(pr->a, 4, open, Ind(pr, jdoc_cat(pr->a, 2, pr->a->softline, ex)),
                                    pr->a->softline, jsf_S(pr, ")")));
        }
        case JSN_AssignmentExpression:
            return jsf_PrintAssignmentExpression(pr);
        case JSN_VariableDeclarator:
            return jsf_PrintVariableDeclarator(pr);
        case JSN_BinaryExpression:
        case JSN_LogicalExpression:
            return jsf_PrintBinaryish(pr);
        case JSN_AssignmentPattern: {
            JsfDoc *l = jsf_PrintKey(pr, K_left);
            JsfDoc *eq = jsf_S(pr, " = ");
            JsfDoc *r = jsf_PrintKey(pr, K_right);
            return jdoc_cat(pr->a, 3, l, eq, r);
        }
        case JSN_MemberExpression:
            return jsf_PrintMemberExpression(pr);
        case JSN_MetaProperty: {
            JsfDoc *m = jsf_PrintKey(pr, K_meta);
            JsfDoc *dot = jsf_S(pr, ".");
            JsfDoc *p = jsf_PrintKey(pr, K_property);
            return jdoc_cat(pr->a, 3, m, dot, p);
        }
        case JSN_Identifier: {
            JsfDoc *name = jsf_Sv(pr, n->str);
            JsfDoc *opt = jsf_PrintOptionalToken(pr);
            JsfDoc *def = jsf_PrintDefiniteToken(pr);
            JsfDoc *ta = jsf_PrintTypeAnnotationProperty(pr, K_typeAnnotation);
            return jdoc_cat(pr->a, 4, name, opt, def, ta);
        }
        case JSN_SpreadElement:
        case JSN_RestElement: {
            JsfDoc *dots = jsf_S(pr, "...");
            JsfDoc *arg = jsf_PrintKey(pr, K_argument);
            JsfDoc *ta = jsf_PrintTypeAnnotationProperty(pr, K_typeAnnotation);
            return jdoc_cat(pr->a, 3, dots, arg, ta);
        }
        case JSN_Decorator: {
            JsfDoc *at = jsf_S(pr, "@");
            return jdoc_cat(pr->a, 2, at, jsf_PrintKey(pr, K_expression));
        }
        case JSN_AccessorProperty:
            return jsf_PrintClassProperty(pr);
        case JSN_FunctionDeclaration:
        case JSN_FunctionExpression:
            return jsf_PrintFunction(pr, a);
        case JSN_ArrowFunctionExpression:
            return jsf_PrintArrowFunction(pr, a);
        case JSN_YieldExpression: {
            JsfParts parts = {NULL, 0, 0};
            jdoc_push(pr->a, &parts, jsf_S(pr, "yield"));
            if (jn_has(n, JS_FLAG_DELEGATE)) jdoc_push(pr->a, &parts, jsf_S(pr, "*"));
            if (jn_argument(n)) {
                jdoc_push(pr->a, &parts, jsf_S(pr, " "));
                jdoc_push(pr->a, &parts, jsf_PrintKey(pr, K_argument));
            }
            return jdoc_cat_parts(pr->a, &parts);
        }
        case JSN_AwaitExpression:
            return jsf_PrintAwait(pr);
        case JSN_ExportDefaultDeclaration:
        case JSN_ExportNamedDeclaration:
        case JSN_ExportAllDeclaration:
            return jsf_PrintExportDeclaration(pr);
        case JSN_ImportDeclaration:
            return jsf_PrintImportDeclaration(pr);
        case JSN_ImportSpecifier:
        case JSN_ExportSpecifier:
        case JSN_ImportNamespaceSpecifier:
        case JSN_ImportDefaultSpecifier:
            return jsf_PrintModuleSpecifier(pr);
        case JSN_ImportAttribute:
            return jsf_PrintProperty(pr);
        case JSN_Program:
        case JSN_BlockStatement:
        case JSN_StaticBlock:
            return jsf_PrintBlock(pr);
        case JSN_ClassBody:
            return jsf_PrintClassBody(pr);
        case JSN_ThrowStatement:
            return jsf_PrintReturnOrThrow(pr, SV_LIT("throw"));
        case JSN_ReturnStatement:
            return jsf_PrintReturnOrThrow(pr, SV_LIT("return"));
        case JSN_NewExpression:
        case JSN_ImportExpression:
        case JSN_CallExpression:
            return jsf_PrintCallExpression(pr);
        case JSN_ObjectExpression:
        case JSN_ObjectPattern:
            return jsf_PrintObject(pr);
        case JSN_Property:
            if (jsf_IsMethod(n)) return jsf_PrintMethod(pr);
            return jsf_PrintProperty(pr);
        case JSN_ArrayExpression:
        case JSN_ArrayPattern:
            return jsf_PrintArray(pr);
        case JSN_SequenceExpression:
            return jsf_PrintSequence(pr);
        case JSN_ThisExpression:
            return jsf_S(pr, "this");
        case JSN_Super:
            return jsf_S(pr, "super");
        case JSN_UnaryExpression:
            return jsf_PrintUnary(pr);
        case JSN_UpdateExpression:
            if (jn_has(n, JS_FLAG_PREFIX)) {
                JsfDoc *op = jsf_Sv(pr, n->op);
                return jdoc_cat(pr->a, 2, op, jsf_PrintKey(pr, K_argument));
            } else {
                JsfDoc *arg = jsf_PrintKey(pr, K_argument);
                return jdoc_cat(pr->a, 2, arg, jsf_Sv(pr, n->op));
            }
        case JSN_ConditionalExpression:
            return jsf_PrintTernary(pr);
        case JSN_VariableDeclaration:
            return jsf_PrintVariableDeclaration(pr);
        case JSN_WithStatement: {
            JsfDoc *kw = jsf_S(pr, "with (");
            JsfDoc *obj = jsf_PrintKey(pr, K_object);
            JsfDoc *close = jsf_S(pr, ")");
            JsfDoc *body = jsf_AdjustClause(pr, jn_body(n), jsf_PrintKey(pr, K_body), false);
            return Grp(pr, jdoc_cat(pr->a, 4, kw, obj, close, body));
        }
        case JSN_IfStatement:
            return jsf_PrintIf(pr);
        case JSN_ForStatement:
            return jsf_PrintFor(pr);
        case JSN_WhileStatement: {
            JsfDoc *kw = jsf_S(pr, "while (");
            JsfDoc *test = GroupIndentSoft(pr, jsf_PrintKey(pr, K_test));
            JsfDoc *close = jsf_S(pr, ")");
            JsfDoc *body = jsf_AdjustClause(pr, jn_body(n), jsf_PrintKey(pr, K_body), false);
            return Grp(pr, jdoc_cat(pr->a, 4, kw, test, close, body));
        }
        case JSN_ForInStatement: {
            JsfDoc *kw = jsf_S(pr, "for (");
            JsfDoc *l = jsf_PrintKey(pr, K_left);
            JsfDoc *in = jsf_S(pr, " in ");
            JsfDoc *r = jsf_PrintKey(pr, K_right);
            JsfDoc *close = jsf_S(pr, ")");
            JsfDoc *body = jsf_AdjustClause(pr, jn_body(n), jsf_PrintKey(pr, K_body), false);
            return Grp(pr, jdoc_cat(pr->a, 6, kw, l, in, r, close, body));
        }
        case JSN_ForOfStatement: {
            JsfDoc *kw = jsf_S(pr, "for");
            JsfDoc *aw = jn_has(n, JS_FLAG_AWAIT) ? jsf_S(pr, " await") : NULL;
            JsfDoc *open = jsf_S(pr, " (");
            JsfDoc *l = jsf_PrintKey(pr, K_left);
            JsfDoc *of = jsf_S(pr, " of ");
            JsfDoc *r = jsf_PrintKey(pr, K_right);
            JsfDoc *close = jsf_S(pr, ")");
            JsfDoc *body = jsf_AdjustClause(pr, jn_body(n), jsf_PrintKey(pr, K_body), false);
            return Grp(pr, jdoc_cat(pr->a, 8, kw, aw, open, l, of, r, close, body));
        }
        case JSN_DoWhileStatement: {
            JsfDoc *clause = jsf_AdjustClause(pr, jn_body(n), jsf_PrintKey(pr, K_body), false);
            JsfParts parts = {NULL, 0, 0};
            jdoc_push(pr->a, &parts, Grp(pr, jdoc_cat(pr->a, 2, jsf_S(pr, "do"), clause)));
            jdoc_push(pr->a, &parts, jn_body(n)->type == JSN_BlockStatement ? jsf_S(pr, " ") : pr->a->hardline);
            jdoc_push(pr->a, &parts, jsf_S(pr, "while ("));
            jdoc_push(pr->a, &parts, GroupIndentSoft(pr, jsf_PrintKey(pr, K_test)));
            jdoc_push(pr->a, &parts, jsf_S(pr, ")"));
            jdoc_push(pr->a, &parts, semi);
            return jdoc_cat_parts(pr->a, &parts);
        }
        case JSN_BreakStatement:
        case JSN_ContinueStatement: {
            JsfParts parts = {NULL, 0, 0};
            jdoc_push(pr->a, &parts, jsf_S(pr, n->type == JSN_BreakStatement ? "break" : "continue"));
            if (jn_label(n)) {
                jdoc_push(pr->a, &parts, jsf_S(pr, " "));
                jdoc_push(pr->a, &parts, jsf_PrintKey(pr, K_label));
            }
            jdoc_push(pr->a, &parts, semi);
            return jdoc_cat_parts(pr->a, &parts);
        }
        case JSN_LabeledStatement: {
            if (jn_body(n)->type == JSN_EmptyStatement) {
                JsfDoc *l = jsf_PrintKey(pr, K_label);
                return jdoc_cat(pr->a, 2, l, jsf_S(pr, ":;"));
            }
            JsfDoc *l = jsf_PrintKey(pr, K_label);
            JsfDoc *colon = jsf_S(pr, ": ");
            JsfDoc *body = jsf_PrintKey(pr, K_body);
            return jdoc_cat(pr->a, 3, l, colon, body);
        }
        case JSN_TryStatement: {
            JsfDoc *kw = jsf_S(pr, "try ");
            JsfDoc *block = jsf_PrintKey(pr, K_block);
            JsfDoc *handler = NULL;
            if (jn_handler(n)) {
                JsfDoc *sp = jsf_S(pr, " ");
                handler = jdoc_cat(pr->a, 2, sp, jsf_PrintKey(pr, K_handler));
            }
            JsfDoc *finalizer = NULL;
            if (jn_finalizer(n)) {
                JsfDoc *kf = jsf_S(pr, " finally ");
                finalizer = jdoc_cat(pr->a, 2, kf, jsf_PrintKey(pr, K_finalizer));
            }
            return jdoc_cat(pr->a, 4, kw, block, handler, finalizer);
        }
        case JSN_CatchClause:
            return jsf_PrintCatch(pr);
        case JSN_SwitchStatement:
            return jsf_PrintSwitch(pr);
        case JSN_SwitchCase:
            return jsf_PrintSwitchCase(pr);
        case JSN_DebuggerStatement:
            return jdoc_cat(pr->a, 2, jsf_S(pr, "debugger"), semi);
        case JSN_ClassDeclaration:
        case JSN_ClassExpression:
            return jsf_PrintClass(pr);
        case JSN_MethodDefinition:
            return jsf_PrintClassMethod(pr);
        case JSN_PropertyDefinition:
            return jsf_PrintClassProperty(pr);
        case JSN_TemplateElement:
            return jdoc_replace_end_of_line(pr->a, jsf_Raw(n));
        case JSN_TemplateLiteral:
            return jsf_PrintTemplateLiteral(pr);
        case JSN_TaggedTemplateExpression:
            return jsf_PrintTaggedTemplateLiteral(pr);
        case JSN_PrivateIdentifier: {
            JsfDoc *hash = jsf_S(pr, "#");
            return jdoc_cat(pr->a, 2, hash, jsf_Sv(pr, n->str));
        }
        default:
            if (n->type >= JSN_Decorator) return jsf_PrintTypescript(pr, a);
            SetUnsupported(pr, n);
            return NULL;
    }
}

typedef struct AncestorCtx {
    const JsNode *n;
} AncestorCtx;

static bool IsAwaitOrBlock(const JsNode *x, void *ctx) {
    (void)ctx;
    return x->type == JSN_AwaitExpression || x->type == JSN_BlockStatement;
}

static bool IsNode(const JsNode *lm, void *ctx) { return lm == ((const AncestorCtx *)ctx)->n; }

JsfDoc *jsf_PrintAwait(JsfPrinter *pr) {
    JsNode *n = jsf_node(pr);
    JsfParts parts = {NULL, 0, 0};
    jdoc_push(pr->a, &parts, jsf_S(pr, "await"));
    if (jn_argument(n)) {
        jdoc_push(pr->a, &parts, jsf_S(pr, " "));
        jdoc_push(pr->a, &parts, jsf_PrintKey(pr, K_argument));
        JsNode *p = jsf_parent(pr);
        if ((jsf_IsCallExpression(p) && jn_callee(p) == n) || (jsf_IsMemberExpression(p) && jn_object(p) == n)) {
            JsfParts inner = {NULL, 0, 0};
            jdoc_push(pr->a, &inner, pr->a->softline);
            jdoc_push_all(pr->a, &inner, &parts);
            JsfDoc *wrapped = jdoc_cat(pr->a, 2, Ind(pr, jdoc_cat_parts(pr->a, &inner)), pr->a->softline);
            JsNode *anc = jsf_FindAncestor(pr, IsAwaitOrBlock, NULL);
            AncestorCtx actx = {n};
            if (!jsf_Is(anc, JSN_AwaitExpression) ||
                !jsf_StartsWithNoLookaheadToken(jn_argument(anc), IsNode, &actx)) {
                return Grp(pr, wrapped);
            }
            return wrapped;
        }
    }
    return jdoc_cat_parts(pr->a, &parts);
}

JsfDoc *jsf_PrintSequence(JsfPrinter *pr) {
    JsNode *p = jsf_parent(pr);
    if (p->type == JSN_ExpressionStatement || p->type == JSN_ForStatement) {
        JsfParts parts = {NULL, 0, 0};
        const JsNodeList *list = jsf_ListOf(jsf_node(pr), K_expressions);
        for (uint32_t i = 0; list && i < list->count; i++) {
            jsf_push_at(pr, K_expressions, (int)i);
            if (i == 0) {
                jdoc_push(pr->a, &parts, jsf_Print(pr));
            } else {
                jdoc_push(pr->a, &parts, jsf_S(pr, ","));
                jdoc_push(pr->a, &parts, Ind(pr, jdoc_cat(pr->a, 2, pr->a->line, jsf_Print(pr))));
            }
            jsf_pop(pr);
        }
        return Grp(pr, jdoc_cat_parts(pr->a, &parts));
    }
    JsfDoc *sep = jdoc_cat(pr->a, 2, jsf_S(pr, ","), pr->a->line);
    JsfParts printed = jsf_PrintAll(pr, K_expressions);
    JsfDoc *parts = jdoc_join(pr->a, sep, &printed);
    const JsfKey k = jsf_key(pr);
    if (((p->type == JSN_ReturnStatement || p->type == JSN_ThrowStatement) && k == K_argument) ||
        (p->type == JSN_ArrowFunctionExpression && k == K_body)) {
        return Grp(pr, IfB(pr, jdoc_cat(pr->a, 2, Ind(pr, jdoc_cat(pr->a, 2, pr->a->softline, parts)), pr->a->softline),
                           parts));
    }
    return Grp(pr, parts);
}

// Group(Cat({S("("), Indent(Cat({softline(), doc})), softline(), S(")")}))
static JsfDoc *GroupParens(JsfPrinter *pr, JsfDoc *open, JsfDoc *d) {
    return Grp(pr, jdoc_cat(pr->a, 4, open, Ind(pr, jdoc_cat(pr->a, 2, pr->a->softline, d)), pr->a->softline,
                            jsf_S(pr, ")")));
}

JsfDoc *jsf_PrintUnary(JsfPrinter *pr) {
    JsNode *n = jsf_node(pr);
    JsfParts parts = {NULL, 0, 0};
    jdoc_push(pr->a, &parts, jsf_Sv(pr, n->op));
    if (n->op.len != 0 && n->op.ptr[n->op.len - 1] >= 'a' && n->op.ptr[n->op.len - 1] <= 'z') {
        jdoc_push(pr->a, &parts, jsf_S(pr, " "));
    }
    if (HasC(pr, jn_argument(n), 0)) {
        JsfDoc *open = jsf_S(pr, "(");
        jdoc_push(pr->a, &parts, GroupParens(pr, open, jsf_PrintKey(pr, K_argument)));
    } else {
        jdoc_push(pr->a, &parts, jsf_PrintKey(pr, K_argument));
    }
    return jdoc_cat_parts(pr->a, &parts);
}

JsfDoc *jsf_PrintVariableDeclaration(JsfPrinter *pr) {
    JsNode *n = jsf_node(pr);
    JsfParts printed = jsf_PrintAll(pr, K_declarations);
    JsNode *p = jsf_parent(pr);
    const bool parent_for =
        p->type == JSN_ForStatement || p->type == JSN_ForInStatement || p->type == JSN_ForOfStatement;
    bool has_value = false;
    for (uint32_t i = 0; i < jn_declarations(n).count; i++) {
        if (jn_init(jn_declarations(n).items[i])) has_value = true;
    }
    JsfDoc *first = NULL;
    bool have_first = false;
    if (printed.len == 1 && !HasC(pr, jn_declarations(n).items[0], 0)) {
        first = printed.items[0];
        have_first = true;
    } else if (printed.len != 0) {
        first = Ind(pr, printed.items[0]);
        have_first = true;
    }
    JsfParts rest = {NULL, 0, 0};
    for (size_t i = 1; i < printed.len; i++) {
        jdoc_push(pr->a, &rest,
                  jdoc_cat(pr->a, 3, jsf_S(pr, ","), has_value && !parent_for ? pr->a->hardline : pr->a->line,
                           printed.items[i]));
    }
    JsfParts parts = {NULL, 0, 0};
    jdoc_push(pr->a, &parts, jsf_PrintDeclareToken(pr));
    jdoc_push(pr->a, &parts, jsf_Sv(pr, n->kind));
    jdoc_push(pr->a, &parts, have_first ? jdoc_cat(pr->a, 2, jsf_S(pr, " "), first) : NULL);
    jdoc_push(pr->a, &parts, Ind(pr, jdoc_cat_parts(pr->a, &rest)));
    if (!(parent_for && jn_body(p) != n)) jdoc_push(pr->a, &parts, pr->opts->semi ? jsf_S(pr, ";") : NULL);
    return Grp(pr, jdoc_cat_parts(pr->a, &parts));
}

JsfDoc *jsf_PrintIf(JsfPrinter *pr) {
    JsNode *n = jsf_node(pr);
    JsfDoc *consequent = jsf_AdjustClause(pr, jn_consequent(n), jsf_PrintKey(pr, K_consequent), false);
    JsfDoc *kw = jsf_S(pr, "if (");
    JsfDoc *test = GroupIndentSoft(pr, jsf_PrintKey(pr, K_test));
    JsfDoc *opening = Grp(pr, jdoc_cat(pr->a, 4, kw, test, jsf_S(pr, ")"), consequent));
    JsfParts parts = {NULL, 0, 0};
    jdoc_push(pr->a, &parts, opening);
    if (jn_alternate(n)) {
        const bool comment_on_own_line = HasC(pr, jn_consequent(n), JSF_C_TRAILING | JSF_C_LINE) ||
                                         jsf_NeedsHardlineAfterDanglingComment(pr, n);
        const bool else_same_line = jn_consequent(n)->type == JSN_BlockStatement && !comment_on_own_line;
        jdoc_push(pr->a, &parts, else_same_line ? jsf_S(pr, " ") : pr->a->hardline);
        if (HasC(pr, n, JSF_C_DANGLING)) {
            jdoc_push(pr->a, &parts, Dangling(pr));
            jdoc_push(pr->a, &parts, comment_on_own_line ? pr->a->hardline : jsf_S(pr, " "));
        }
        jdoc_push(pr->a, &parts, jsf_S(pr, "else"));
        jdoc_push(pr->a, &parts,
                  Grp(pr, jsf_AdjustClause(pr, jn_alternate(n), jsf_PrintKey(pr, K_alternate),
                                           jn_alternate(n)->type == JSN_IfStatement)));
    }
    return jdoc_cat_parts(pr->a, &parts);
}

JsfDoc *jsf_PrintFor(JsfPrinter *pr) {
    JsNode *n = jsf_node(pr);
    JsfDoc *body = jsf_AdjustClause(pr, jn_body(n), jsf_PrintKey(pr, K_body), false);
    JsfDoc *dangling = Dangling(pr);
    JsfDoc *printed_comments = dangling ? jdoc_cat(pr->a, 2, dangling, pr->a->softline) : NULL;
    if (!jn_init(n) && !jn_test(n) && !jn_update(n)) {
        return jdoc_cat(pr->a, 2, printed_comments, Grp(pr, jdoc_cat(pr->a, 2, jsf_S(pr, "for (;;)"), body)));
    }
    JsfDoc *kw = jsf_S(pr, "for (");
    JsfDoc *init = jsf_PrintKey(pr, K_init);
    JsfDoc *semi1 = jsf_S(pr, ";");
    JsfDoc *test = jsf_PrintKey(pr, K_test);
    JsfDoc *semi2 = jsf_S(pr, ";");
    JsfDoc *update = jsf_PrintKey(pr, K_update);
    JsfDoc *head = Grp(pr, jdoc_cat(pr->a, 2,
                                    Ind(pr, jdoc_cat(pr->a, 8, pr->a->softline, init, semi1, pr->a->line, test, semi2,
                                                     pr->a->line, update)),
                                    pr->a->softline));
    return jdoc_cat(pr->a, 2, printed_comments, Grp(pr, jdoc_cat(pr->a, 4, kw, head, jsf_S(pr, ")"), body)));
}

static bool CatchParamComment(JsfComment *c, void *ctx) {
    JsfPrinter *pr = (JsfPrinter *)ctx;
    return !jsf_IsBlockComment(c) || (c->leading && jsf_HasNewline(pr, c->end, false)) ||
           (c->trailing && jsf_HasNewline(pr, c->start, true));
}

JsfDoc *jsf_PrintCatch(JsfPrinter *pr) {
    JsNode *n = jsf_node(pr);
    if (jn_param(n)) {
        const bool param_has_comments = jsf_HasComment(pr, jn_param(n), 0, CatchParamComment, pr);
        JsfDoc *param = jsf_PrintKey(pr, K_param);
        JsfDoc *kw = jsf_S(pr, "catch ");
        JsfDoc *wrapped =
            param_has_comments
                ? jdoc_cat(pr->a, 4, jsf_S(pr, "("), Ind(pr, jdoc_cat(pr->a, 2, pr->a->softline, param)),
                           pr->a->softline, jsf_S(pr, ") "))
                : jdoc_cat(pr->a, 3, jsf_S(pr, "("), param, jsf_S(pr, ") "));
        return jdoc_cat(pr->a, 3, kw, wrapped, jsf_PrintKey(pr, K_body));
    }
    JsfDoc *kw = jsf_S(pr, "catch ");
    return jdoc_cat(pr->a, 2, kw, jsf_PrintKey(pr, K_body));
}

JsfDoc *jsf_PrintSwitch(JsfPrinter *pr) {
    JsNode *n = jsf_node(pr);
    JsfParts cases = {NULL, 0, 0};
    const JsNodeList *list = jsf_ListOf(n, K_cases);
    for (uint32_t i = 0; list && i < list->count; i++) {
        jsf_push_at(pr, K_cases, (int)i);
        JsNode *c = jsf_node(pr);
        JsfDoc *printed = jsf_Print(pr);
        jdoc_push(pr->a, &cases,
                  jdoc_cat(pr->a, 2, printed,
                           !jsf_IsLast(pr) && jsf_IsNextLineEmpty(pr, c) ? pr->a->hardline : NULL));
        jsf_pop(pr);
    }
    JsfDoc *open = jsf_S(pr, "switch (");
    JsfDoc *disc = jsf_PrintKey(pr, K_discriminant);
    JsfDoc *head = GroupParens(pr, open, disc);
    JsfDoc *brace = jsf_S(pr, " {");
    JsfDoc *body = jn_cases(n).count == 0
                       ? NULL
                       : Ind(pr, jdoc_cat(pr->a, 2, pr->a->hardline, jdoc_join(pr->a, pr->a->hardline, &cases)));
    return jdoc_cat(pr->a, 5, head, brace, body, pr->a->hardline, jsf_S(pr, "}"));
}

JsfDoc *jsf_PrintSwitchCase(JsfPrinter *pr) {
    JsNode *n = jsf_node(pr);
    JsfParts parts = {NULL, 0, 0};
    if (jn_test(n)) {
        jdoc_push(pr->a, &parts, jsf_S(pr, "case "));
        jdoc_push(pr->a, &parts, jsf_PrintKey(pr, K_test));
        jdoc_push(pr->a, &parts, jsf_S(pr, ":"));
    } else {
        jdoc_push(pr->a, &parts, jsf_S(pr, "default:"));
    }
    if (HasC(pr, n, JSF_C_DANGLING)) {
        jdoc_push(pr->a, &parts, jsf_S(pr, " "));
        jdoc_push(pr->a, &parts, Dangling(pr));
    }
    size_t count = 0;
    const JsNode *only = NULL;
    for (uint32_t i = 0; i < jn_consequent_list(n).count; i++) {
        JsNode *s = jn_consequent_list(n).items[i];
        if (s->type != JSN_EmptyStatement) {
            if (count == 0) only = s;
            count++;
        }
    }
    if (count != 0) {
        JsfDoc *cons = jsf_PrintStatementSequence(pr, K_consequent);
        jdoc_push(pr->a, &parts,
                  count == 1 && only->type == JSN_BlockStatement
                      ? jdoc_cat(pr->a, 2, jsf_S(pr, " "), cons)
                      : Ind(pr, jdoc_cat(pr->a, 2, pr->a->hardline, cons)));
    }
    return jdoc_cat_parts(pr->a, &parts);
}

// ---------------------------------------------------------------- function.js

static bool CommentSpansLines(JsfComment *c, void *ctx) {
    return jsf_HasNewlineInRange((JsfPrinter *)ctx, c->start, c->end);
}

bool jsf_ReturnArgumentHasLeadingComment(JsfPrinter *pr, const JsNode *arg) {
    if (jsf_HasLeadingOwnLineComment(pr, arg) ||
        (jsf_HasComment(pr, arg, JSF_C_LEADING, CommentSpansLines, pr) && !jsf_IsJsxElement(arg))) {
        return true;
    }
    if (jsf_HasNakedLeftSide(arg)) {
        const JsNode *left_most = arg;
        const JsNode *next;
        while ((next = jsf_GetLeftSide(left_most))) {
            left_most = next;
            if (jsf_HasLeadingOwnLineComment(pr, left_most)) return true;
        }
    }
    return false;
}

JsfDoc *jsf_PrintReturnOrThrow(JsfPrinter *pr, StrView keyword) {
    JsNode *n = jsf_node(pr);
    JsfDoc *semi = pr->opts->semi ? jsf_S(pr, ";") : NULL;
    JsfParts parts = {NULL, 0, 0};
    jdoc_push(pr->a, &parts, jsf_Sv(pr, keyword));
    if (jn_argument(n)) {
        JsfDoc *arg = jsf_PrintKey(pr, K_argument);
        if (jsf_ReturnArgumentHasLeadingComment(pr, jn_argument(n))) {
            arg = jdoc_cat(pr->a, 4, jsf_S(pr, "("), Ind(pr, jdoc_cat(pr->a, 2, pr->a->hardline, arg)),
                           pr->a->hardline, jsf_S(pr, ")"));
        } else if (jsf_IsBinaryish(jn_argument(n))) {
            arg = Grp(pr, jdoc_cat(pr->a, 4, IfB(pr, jsf_S(pr, "("), NULL),
                                   Ind(pr, jdoc_cat(pr->a, 2, pr->a->softline, arg)), pr->a->softline,
                                   IfB(pr, jsf_S(pr, ")"), NULL)));
        }
        jdoc_push(pr->a, &parts, jsf_S(pr, " "));
        jdoc_push(pr->a, &parts, arg);
    }
    const bool has_dangling = HasC(pr, n, JSF_C_DANGLING);
    const bool semi_before = semi && has_dangling && HasC(pr, n, JSF_C_LAST | JSF_C_LINE);
    if (semi_before) jdoc_push(pr->a, &parts, semi);
    if (has_dangling) {
        jdoc_push(pr->a, &parts, jsf_S(pr, " "));
        jdoc_push(pr->a, &parts, Dangling(pr));
    }
    if (!semi_before) jdoc_push(pr->a, &parts, semi);
    return jdoc_cat_parts(pr->a, &parts);
}

static bool IsMethodValuePath(const JsNode *n, JsfKey k, const JsNode *p) {
    return k == K_value && n->type == JSN_FunctionExpression &&
           (p->type == JSN_MethodDefinition || p->type == JSN_TSAbstractMethodDefinition ||
            (p->type == JSN_Property && jsf_IsMethod(p)));
}

JsfDoc *jsf_PrintReturnType(JsfPrinter *pr) { return jsf_PrintTypeAnnotationProperty(pr, K_returnType); }

JsfDoc *jsf_PrintFunction(JsfPrinter *pr, const JsfArgs *a) {
    JsNode *n = jsf_node(pr);
    if (IsMethodValuePath(n, jsf_key(pr), jsf_parent(pr))) return jsf_PrintMethodValue(pr);
    bool expand_arg = false;
    if ((n->type == JSN_FunctionDeclaration || n->type == JSN_FunctionExpression) && a && a->expand_last) {
        JsNode *p = jsf_parent(pr);
        if (jsf_IsCallExpression(p)) {
            bool all_ident = true;
            for (uint32_t i = 0; i < jn_params(n).count; i++) {
                const JsNode *q = jn_params(n).items[i];
                if (q->type != JSN_Identifier || jn_typeAnnotation(q)) all_ident = false;
            }
            if (jsf_GetCallArguments(pr, p).len > 1 || all_ident) expand_arg = true;
        }
    }
    JsfParts parts = {NULL, 0, 0};
    jdoc_push(pr->a, &parts, jsf_PrintDeclareToken(pr));
    jdoc_push(pr->a, &parts, jn_has(n, JS_FLAG_ASYNC) ? jsf_S(pr, "async ") : NULL);
    jdoc_push(pr->a, &parts, jsf_S(pr, jn_has(n, JS_FLAG_GENERATOR) ? "function* " : "function "));
    jdoc_push(pr->a, &parts, jn_id(n) ? jsf_PrintKey(pr, K_id) : NULL);
    JsfDoc *params = jsf_PrintFunctionParameters(pr, expand_arg, false);
    if (pr->bailout) return NULL;  // ArgExpansionBailout
    JsfDoc *return_type = jsf_PrintReturnType(pr);
    const bool group_params = jsf_ShouldGroupFunctionParameters(pr, n, return_type);
    jdoc_push(pr->a, &parts, jsf_PrintFunctionTypeParameters(pr));
    jdoc_push(pr->a, &parts, Grp(pr, jdoc_cat(pr->a, 2, group_params ? Grp(pr, params) : params, return_type)));
    jdoc_push(pr->a, &parts, jn_body(n) ? jsf_S(pr, " ") : NULL);
    jdoc_push(pr->a, &parts, jsf_PrintKey(pr, K_body));
    if (pr->opts->semi && (jn_has_ts(n, JS_TS_DECLARE) || !jn_body(n))) jdoc_push(pr->a, &parts, jsf_S(pr, ";"));
    return jdoc_cat_parts(pr->a, &parts);
}

JsfDoc *jsf_PrintMethod(JsfPrinter *pr) {
    JsNode *n = jsf_node(pr);
    JsNode *value = jn_value(n) ? jn_value(n) : n;
    JsfParts parts = {NULL, 0, 0};
    const StrView kind = n->kind;
    if (kind.len == 0 || sv_eq_cstr(kind, "init") || sv_eq_cstr(kind, "method") || sv_eq_cstr(kind, "constructor")) {
        if (jn_has(value, JS_FLAG_ASYNC)) jdoc_push(pr->a, &parts, jsf_S(pr, "async "));
    } else {
        jdoc_push(pr->a, &parts, jsf_Sv(pr, kind));
        jdoc_push(pr->a, &parts, jsf_S(pr, " "));
    }
    if (jn_has(value, JS_FLAG_GENERATOR)) jdoc_push(pr->a, &parts, jsf_S(pr, "*"));
    jdoc_push(pr->a, &parts, jsf_PrintPropertyKey(pr));
    jdoc_push(pr->a, &parts, jn_has_ts(n, JS_TS_OPTIONAL) ? jsf_S(pr, "?") : NULL);
    jdoc_push(pr->a, &parts, n == value ? jsf_PrintMethodValue(pr) : jsf_PrintKey(pr, K_value));
    return jdoc_cat_parts(pr->a, &parts);
}

JsfDoc *jsf_PrintMethodValue(JsfPrinter *pr) {
    JsNode *n = jsf_node(pr);
    JsfDoc *params = jsf_PrintFunctionParameters(pr, false, false);
    JsfDoc *return_type = jsf_PrintReturnType(pr);
    const bool should_break = jsf_ShouldBreakFunctionParameters(pr, n);
    const bool group_params = jsf_ShouldGroupFunctionParameters(pr, n, return_type);
    JsfParts parts = {NULL, 0, 0};
    jdoc_push(pr->a, &parts, jsf_PrintFunctionTypeParameters(pr));
    JsfDoc *p = should_break ? jdoc_group(pr->a, params, true, 0) : group_params ? Grp(pr, params) : params;
    jdoc_push(pr->a, &parts, Grp(pr, jdoc_cat(pr->a, 2, p, return_type)));
    if (jn_body(n)) {
        jdoc_push(pr->a, &parts, jsf_S(pr, " "));
        jdoc_push(pr->a, &parts, jsf_PrintKey(pr, K_body));
    } else {
        jdoc_push(pr->a, &parts, pr->opts->semi ? jsf_S(pr, ";") : NULL);
    }
    return jdoc_cat_parts(pr->a, &parts);
}

// ---------------------------------------------------------------- property.js

static bool IsSimpleNumber(StrView s) {
    // ^(?:\d+|\d+\.\d+)$
    size_t i = 0;
    while (i < s.len && s.ptr[i] >= '0' && s.ptr[i] <= '9') i++;
    if (i == 0) return false;
    if (i == s.len) return true;
    if (s.ptr[i] != '.') return false;
    size_t j = i + 1;
    while (j < s.len && s.ptr[j] >= '0' && s.ptr[j] <= '9') j++;
    return j > i + 1 && j == s.len;
}

static bool IsEs5IdentifierName(StrView s) {
    if (s.len == 0) return false;
    for (size_t i = 0; i < s.len; i++) {
        const unsigned char c = (unsigned char)s.ptr[i];
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '$' || c == '_' ||
                        (i > 0 && c >= '0' && c <= '9');
        if (!ok) return false;
    }
    return true;
}

// JavaScript's String(Number(s)) == s, for a simple decimal string `s`.
// (The C++ parsed with std::from_chars and printed the shortest round-trip
// digits the way Number.prototype.toString does; a value out of double
// range gave "" there and "Infinity"/"0"/an exponent form here -- never
// equal to a simple decimal string either way.)
static bool JsNumberStringIs(StrView s) {
    double v = 0;
    if (!sv_parse_double(s, &v)) return s.len == 0;
    Str out = STR_INIT;
    js_number_to_string(&out, v);
    const bool eq = sv_eq(str_view(&out), s);
    str_free(&out);
    return eq;
}

bool jsf_IsStringKeySafeToUnquote(const JsfPrinter *pr, const JsNode *prop) {
    const JsNode *k = jn_key(prop);
    if (!jsf_IsStringLiteral(k)) return false;
    Str printed = STR_INIT;
    PrintStringInto(pr, jsf_Raw(k), &printed);
    const bool same = sv_eq(sv_sub(str_view(&printed), 1, printed.len - 2), k->str2);
    str_free(&printed);
    if (!same) return false;
    if (IsEs5IdentifierName(k->str2) && !(pr->opts->typescript && prop->type == JSN_PropertyDefinition)) return true;
    if (IsSimpleNumber(k->str2) && JsNumberStringIs(k->str2) && prop->type != JSN_ImportAttribute &&
        !pr->opts->typescript) {
        return true;
    }
    return false;
}

JsfDoc *jsf_PrintPropertyKey(JsfPrinter *pr) {
    JsNode *n = jsf_node(pr);
    if (jn_has(n, JS_FLAG_COMPUTED)) {
        JsfDoc *open = jsf_S(pr, "[");
        JsfDoc *key = jsf_PrintKey(pr, K_key);
        return jdoc_cat(pr->a, 3, open, key, jsf_S(pr, "]"));
    }
    JsNode *k = jn_key(n);
    if (jsf_IsStringKeySafeToUnquote(pr, n)) {
        const StrView v = k->str2;
        JsfDoc *d = (v.len != 0 && v.ptr[0] >= '0' && v.ptr[0] <= '9') ? jdoc_str(pr->a, jsf_PrintNumber(pr, v))
                                                                        : jsf_Sv(pr, v);
        jsf_push(pr, K_key);
        JsfDoc *r = jsf_PrintComments(pr, d);
        jsf_pop(pr);
        return r;
    }
    return jsf_PrintKey(pr, K_key);
}

JsfDoc *jsf_PrintProperty(JsfPrinter *pr) {
    JsNode *n = jsf_node(pr);
    if (jn_has(n, JS_FLAG_SHORTHAND)) return jsf_PrintKey(pr, K_value);
    JsfDoc *key = jsf_PrintPropertyKey(pr);
    return jsf_PrintAssignment(pr, key, jsf_S(pr, ":"), K_value);
}

// ---------------------------------------------------------------- class.js

static size_t HeritageCount(const JsNode *n) { return (jn_superClass(n) ? 1u : 0u) + jn_implements(n).count; }

bool jsf_ShouldIndentOnlyHeritageClauses(JsfPrinter *pr, const JsNode *n) {
    return jn_typeParameters(n) && !HasC(pr, jn_typeParameters(n), JSF_C_TRAILING | JSF_C_LINE) &&
           HeritageCount(n) <= 1;
}

JsfDoc *jsf_PrintHeritageClauses(JsfPrinter *pr, JsfKey list_key, StrView list_name) {
    JsNode *n = jsf_node(pr);
    const JsNodeList *list = jsf_ListOf(n, list_key);
    if (!list || list->count == 0) return NULL;
    JsfDoc *comments = jsf_PrintDanglingComments(pr, false, NULL, NULL, list_key);
    JsfParts printed = jsf_PrintAll(pr, list_key);
    JsfDoc *lead = jsf_ShouldIndentOnlyHeritageClauses(pr, n)
                       ? jdoc_if_break(pr->a, jsf_S(pr, " "), pr->a->line,
                                       jsf_TypeParametersGroupId(pr, jn_typeParameters(n)))
                       : pr->a->line;
    JsfDoc *name = jsf_Sv(pr, list_name);
    JsfDoc *sep = jdoc_cat(pr->a, 2, jsf_S(pr, ","), pr->a->line);
    JsfDoc *items = Grp(pr, Ind(pr, jdoc_cat(pr->a, 2, pr->a->line, jdoc_join(pr->a, sep, &printed))));
    return jdoc_cat(pr->a, 5, lead, comments, comments ? pr->a->hardline : NULL, name, items);
}

JsfDoc *jsf_PrintClass(JsfPrinter *pr) {
    JsNode *n = jsf_node(pr);
    JsfParts parts = {NULL, 0, 0};
    jdoc_push(pr->a, &parts, jsf_PrintDeclareToken(pr));
    jdoc_push(pr->a, &parts, jsf_PrintAbstractToken(pr));
    jdoc_push(pr->a, &parts, jsf_S(pr, "class"));
    const bool group_mode = HasC(pr, jn_id(n), JSF_C_TRAILING) || HasC(pr, jn_typeParameters(n), JSF_C_TRAILING) ||
                            HasC(pr, jn_superClass(n), 0) || jn_implements(n).count != 0;
    JsfParts parts_group = {NULL, 0, 0}, extends_parts = {NULL, 0, 0};
    if (jn_id(n)) {
        jdoc_push(pr->a, &parts_group, jsf_S(pr, " "));
        jdoc_push(pr->a, &parts_group, jsf_PrintKey(pr, K_id));
    }
    jdoc_push(pr->a, &parts_group, jsf_PrintKey(pr, K_typeParameters));
    if (jn_superClass(n)) {
        JsfDoc *printed = jsf_PrintKey(pr, K_superClass);
        // printSuperClass
        if (jsf_parent(pr)->type == JSN_AssignmentExpression) {
            JsfDoc *open = jsf_S(pr, "(");
            printed = Grp(pr, IfB(pr,
                                  jdoc_cat(pr->a, 4, open, Ind(pr, jdoc_cat(pr->a, 2, pr->a->softline, printed)),
                                           pr->a->softline, jsf_S(pr, ")")),
                                  printed));
        }
        printed = jdoc_cat(pr->a, 2, printed, jsf_PrintKey(pr, K_typeArguments));  // superTypeArguments
        jsf_push(pr, K_superClass);
        JsfDoc *ext = jsf_S(pr, "extends ");
        JsfDoc *with_comments = jdoc_cat(pr->a, 2, ext, jsf_PrintComments(pr, printed));
        jsf_pop(pr);
        if (group_mode) {
            jdoc_push(pr->a, &extends_parts, pr->a->line);
            jdoc_push(pr->a, &extends_parts, Grp(pr, with_comments));
        } else {
            jdoc_push(pr->a, &extends_parts, jsf_S(pr, " "));
            jdoc_push(pr->a, &extends_parts, with_comments);
        }
    }
    jdoc_push(pr->a, &extends_parts, jsf_PrintHeritageClauses(pr, K_implements, SV_LIT("implements")));
    JsfGroupId heritage_id = 0;
    if (group_mode) {
        JsfDoc *printed_group;
        JsfParts g = jdoc_parts_of(pr->a, parts_group.items, parts_group.len);
        if (jsf_ShouldIndentOnlyHeritageClauses(pr, n)) {
            jdoc_push(pr->a, &g, Ind(pr, jdoc_cat_parts(pr->a, &extends_parts)));
            printed_group = jdoc_cat_parts(pr->a, &g);
        } else {
            jdoc_push(pr->a, &g, jdoc_cat_parts(pr->a, &extends_parts));
            printed_group = Ind(pr, jdoc_cat_parts(pr->a, &g));
        }
        heritage_id = jsf_HeritageGroupId(pr, n);
        jdoc_push(pr->a, &parts, jdoc_group(pr->a, printed_group, false, heritage_id));
    } else {
        jdoc_push_all(pr->a, &parts, &parts_group);
        jdoc_push_all(pr->a, &parts, &extends_parts);
    }
    if (group_mode && jn_body_list(jn_body(n)).count != 0) {
        jdoc_push(pr->a, &parts, jdoc_if_break(pr->a, pr->a->hardline, jsf_S(pr, " "), heritage_id));
    } else {
        jdoc_push(pr->a, &parts, jsf_S(pr, " "));
    }
    jdoc_push(pr->a, &parts, jsf_PrintKey(pr, K_body));
    return jdoc_cat_parts(pr->a, &parts);
}

static JsfGroupId GroupIdFor(JsfPrinter *pr, IntMap *m, const JsNode *n) {
    JsfGroupId *hit = (JsfGroupId *)intmap_get(m, NodeKey(n));
    if (hit) return *hit;
    const JsfGroupId id = jdoc_new_id(pr->a);
    *(JsfGroupId *)intmap_put(m, NodeKey(n), NULL) = id;
    return id;
}

JsfGroupId jsf_HeritageGroupId(JsfPrinter *pr, const JsNode *n) { return GroupIdFor(pr, &pr->heritage_ids, n); }

JsfGroupId jsf_TypeParametersGroupId(JsfPrinter *pr, const JsNode *n) {
    return GroupIdFor(pr, &pr->type_params_ids, n);
}

JsfDoc *jsf_PrintClassMethod(JsfPrinter *pr) {
    JsNode *n = jsf_node(pr);
    JsfParts parts = {NULL, 0, 0};
    if (jn_decorators(n).count != 0) jdoc_push(pr->a, &parts, jsf_PrintClassMemberDecorators(pr));
    jdoc_push(pr->a, &parts, jsf_PrintAccessibilityToken(pr));
    if (jn_has(n, JS_FLAG_STATIC)) jdoc_push(pr->a, &parts, jsf_S(pr, "static "));
    jdoc_push(pr->a, &parts, jsf_PrintAbstractToken(pr));
    if (jn_has_ts(n, JS_TS_OVERRIDE)) jdoc_push(pr->a, &parts, jsf_S(pr, "override "));
    jdoc_push(pr->a, &parts, jsf_PrintMethod(pr));
    return jdoc_cat_parts(pr->a, &parts);
}

static bool IsAbstractProperty(const JsNode *n) {
    return n->type == JSN_TSAbstractPropertyDefinition || n->type == JSN_TSAbstractAccessorProperty;
}

JsfDoc *jsf_PrintClassProperty(JsfPrinter *pr) {
    JsNode *n = jsf_node(pr);
    JsfParts parts = {NULL, 0, 0};
    if (jn_decorators(n).count != 0) jdoc_push(pr->a, &parts, jsf_PrintClassMemberDecorators(pr));
    jdoc_push(pr->a, &parts, jsf_PrintDeclareToken(pr));
    jdoc_push(pr->a, &parts, jsf_PrintAccessibilityToken(pr));
    if (jn_has(n, JS_FLAG_STATIC)) jdoc_push(pr->a, &parts, jsf_S(pr, "static "));
    jdoc_push(pr->a, &parts, jsf_PrintAbstractToken(pr));
    if (jn_has_ts(n, JS_TS_OVERRIDE)) jdoc_push(pr->a, &parts, jsf_S(pr, "override "));
    if (jn_has_ts(n, JS_TS_READONLY)) jdoc_push(pr->a, &parts, jsf_S(pr, "readonly "));
    if (n->type == JSN_AccessorProperty || n->type == JSN_TSAbstractAccessorProperty) {
        jdoc_push(pr->a, &parts, jsf_S(pr, "accessor "));
    }
    jdoc_push(pr->a, &parts, jsf_PrintPropertyKey(pr));
    jdoc_push(pr->a, &parts, jsf_PrintOptionalToken(pr));
    jdoc_push(pr->a, &parts, jsf_PrintDefiniteToken(pr));
    jdoc_push(pr->a, &parts, jsf_PrintTypeAnnotationProperty(pr, K_typeAnnotation));
    JsfDoc *left = jdoc_cat_parts(pr->a, &parts);
    JsfDoc *assign = jsf_PrintAssignment(pr, left, jsf_S(pr, " ="), IsAbstractProperty(n) ? K_None : K_value);
    return jdoc_cat(pr->a, 2, assign, pr->opts->semi ? jsf_S(pr, ";") : NULL);
}

static bool IsClassPropertyNode(const JsNode *n) {
    return n->type == JSN_PropertyDefinition || n->type == JSN_AccessorProperty ||
           n->type == JSN_TSAbstractPropertyDefinition || n->type == JSN_TSAbstractAccessorProperty;
}

static bool ShouldPrintSemicolonAfterClassProperty(const JsNode *n, const JsNode *next) {
    const JsNode *k = jn_key(n);
    if (!jn_has(n, JS_FLAG_COMPUTED) && jsf_Is(k, JSN_Identifier) &&
        (sv_eq_cstr(k->str, "static") || sv_eq_cstr(k->str, "get") || sv_eq_cstr(k->str, "set")) && !jn_value(n) &&
        !jn_typeAnnotation(n)) {
        return true;
    }
    if (!next) return false;
    if (jn_has(next, JS_FLAG_STATIC) || next->accessibility.len != 0 || jn_has_ts(next, JS_TS_READONLY)) {
        return false;
    }
    if (!jn_has(next, JS_FLAG_COMPUTED)) {
        const JsNode *nk = jn_key(next);
        if (jsf_Is(nk, JSN_Identifier) && (sv_eq_cstr(nk->str, "in") || sv_eq_cstr(nk->str, "instanceof"))) {
            return true;
        }
    }
    switch (next->type) {
        case JSN_PropertyDefinition:
        case JSN_TSAbstractPropertyDefinition:
            return jn_has(next, JS_FLAG_COMPUTED);
        case JSN_MethodDefinition:
        case JSN_TSAbstractMethodDefinition: {
            const JsNode *v = jn_value(next);
            if ((v && jn_has(v, JS_FLAG_ASYNC)) || sv_eq_cstr(next->kind, "get") || sv_eq_cstr(next->kind, "set")) {
                return false;
            }
            return jn_has(next, JS_FLAG_COMPUTED) || (v && jn_has(v, JS_FLAG_GENERATOR));
        }
        case JSN_TSIndexSignature:
            return true;
        default:
            return false;
    }
}

JsfDoc *jsf_PrintClassBody(JsfPrinter *pr) {
    JsNode *n = jsf_node(pr);
    JsfParts parts = {NULL, 0, 0};
    const JsNodeList *list = jsf_ListOf(n, K_body);
    for (uint32_t i = 0; list && i < list->count; i++) {
        jsf_push_at(pr, K_body, (int)i);
        JsNode *m = jsf_node(pr);
        jdoc_push(pr->a, &parts, jsf_Print(pr));
        if (!pr->opts->semi && IsClassPropertyNode(m) && ShouldPrintSemicolonAfterClassProperty(m, jsf_Next(pr))) {
            jdoc_push(pr->a, &parts, jsf_S(pr, ";"));
        }
        if (!jsf_IsLast(pr)) {
            jdoc_push(pr->a, &parts, pr->a->hardline);
            if (jsf_IsNextLineEmpty(pr, m)) jdoc_push(pr->a, &parts, pr->a->hardline);
        }
        jsf_pop(pr);
    }
    if (HasC(pr, n, JSF_C_DANGLING)) jdoc_push(pr->a, &parts, Dangling(pr));
    JsfDoc *open = jsf_S(pr, "{");
    JsfDoc *body = parts.len == 0 ? NULL
                                  : jdoc_cat(pr->a, 2,
                                             Ind(pr, jdoc_cat(pr->a, 2, pr->a->hardline,
                                                              jdoc_cat_parts(pr->a, &parts))),
                                             pr->a->hardline);
    return jdoc_cat(pr->a, 3, open, body, jsf_S(pr, "}"));
}

// ---------------------------------------------------------------- module.js

bool jsf_ShouldPrintSpecifiers(const JsfPrinter *pr, const JsNode *n) {
    if (n->type != JSN_ImportDeclaration || jn_specifiers(n).count != 0 || jn_has_ts(n, JS_TS_TYPE_ONLY)) return true;
    // (GetTextWithoutComments only writes its result into the doc arena)
    StrView tv = jsf_GetTextWithoutComments((JsfPrinter *)pr, n->start, jn_source(n)->start);
    while (tv.len != 0) {
        const char c = tv.ptr[tv.len - 1];
        if (!(c == ' ' || c == '\n' || c == '\t' || c == '\r')) break;
        tv.len--;
    }
    return tv.len >= 4 && sv_eq(sv_tail(tv, tv.len - 4), SV_LIT("from"));
}

JsfDoc *jsf_PrintModuleSource(JsfPrinter *pr) {
    JsNode *n = jsf_node(pr);
    if (!jn_source(n)) return NULL;
    JsfParts parts = {NULL, 0, 0};
    if (jsf_ShouldPrintSpecifiers(pr, n)) jdoc_push(pr->a, &parts, jsf_S(pr, " from"));
    jdoc_push(pr->a, &parts, jsf_S(pr, " "));
    jdoc_push(pr->a, &parts, jsf_PrintKey(pr, K_source));
    return jdoc_cat_parts(pr->a, &parts);
}

JsfDoc *jsf_PrintModuleSpecifiers(JsfPrinter *pr) {
    JsNode *n = jsf_node(pr);
    if (!jsf_ShouldPrintSpecifiers(pr, n)) return NULL;
    JsfParts parts = {NULL, 0, 0};
    jdoc_push(pr->a, &parts, jsf_S(pr, " "));
    if (jn_specifiers(n).count != 0) {
        JsfParts standalone = {NULL, 0, 0}, grouped = {NULL, 0, 0};
        const JsNodeList *list = jsf_ListOf(n, K_specifiers);
        for (uint32_t i = 0; list && i < list->count; i++) {
            jsf_push_at(pr, K_specifiers, (int)i);
            const uint8_t t = jsf_node(pr)->type;
            if (t == JSN_ImportNamespaceSpecifier || t == JSN_ImportDefaultSpecifier) {
                jdoc_push(pr->a, &standalone, jsf_Print(pr));
            } else {
                jdoc_push(pr->a, &grouped, jsf_Print(pr));
            }
            jsf_pop(pr);
        }
        jdoc_push(pr->a, &parts, jdoc_join(pr->a, jsf_S(pr, ", "), &standalone));
        if (grouped.len != 0) {
            if (standalone.len != 0) jdoc_push(pr->a, &parts, jsf_S(pr, ", "));
            bool any_comment = false;
            for (uint32_t i = 0; i < jn_specifiers(n).count; i++) {
                if (HasC(pr, jn_specifiers(n).items[i], 0)) any_comment = true;
            }
            const bool can_break = grouped.len > 1 || standalone.len != 0 || any_comment;
            JsfDoc *bl = pr->opts->bracket_spacing ? pr->a->line : pr->a->softline;
            if (can_break) {
                JsfDoc *open = jsf_S(pr, "{");
                JsfDoc *sep = jdoc_cat(pr->a, 2, jsf_S(pr, ","), pr->a->line);
                JsfDoc *items = Ind(pr, jdoc_cat(pr->a, 2, bl, jdoc_join(pr->a, sep, &grouped)));
                JsfDoc *comma = IfB(pr, jsf_S(pr, ","), NULL);
                jdoc_push(pr->a, &parts, Grp(pr, jdoc_cat(pr->a, 5, open, items, comma, bl, jsf_S(pr, "}"))));
            } else {
                JsfParts g = {NULL, 0, 0};
                jdoc_push(pr->a, &g, jsf_S(pr, "{"));
                jdoc_push(pr->a, &g, pr->opts->bracket_spacing ? jsf_S(pr, " ") : NULL);
                jdoc_push_all(pr->a, &g, &grouped);
                jdoc_push(pr->a, &g, pr->opts->bracket_spacing ? jsf_S(pr, " ") : NULL);
                jdoc_push(pr->a, &g, jsf_S(pr, "}"));
                jdoc_push(pr->a, &parts, jdoc_cat_parts(pr->a, &g));
            }
        }
    } else {
        jdoc_push(pr->a, &parts, jsf_S(pr, "{}"));
    }
    return jdoc_cat_parts(pr->a, &parts);
}

JsfDoc *jsf_PrintImportAttributes(JsfPrinter *pr) {
    JsNode *n = jsf_node(pr);
    if (!jn_source(n)) return NULL;
    const JsNodeList *attrs = &jn_attributes(n);
    const StrView between =
        jsf_GetTextWithoutComments(pr, jn_source(n)->end, attrs->count == 0 ? n->end : attrs->items[0]->start);
    const StrView t = jsf_TrimJs(between);
    StrView keyword = {NULL, 0};
    if (sv_starts_with(t, SV_LIT("assert"))) {
        keyword = SV_LIT("assert");
    } else if (sv_starts_with(t, SV_LIT("with"))) {
        keyword = SV_LIT("with");
    } else if (attrs->count != 0) {
        keyword = SV_LIT("with");
    }
    if (keyword.len == 0) return NULL;
    JsfParts parts = {NULL, 0, 0};
    jdoc_push(pr->a, &parts, jsf_S(pr, " "));
    jdoc_push(pr->a, &parts, jsf_Sv(pr, keyword));
    jdoc_push(pr->a, &parts, jsf_S(pr, " {"));
    if (attrs->count != 0) {
        if (pr->opts->bracket_spacing) jdoc_push(pr->a, &parts, jsf_S(pr, " "));
        JsfDoc *sep = jsf_S(pr, ", ");
        JsfParts printed = jsf_PrintAll(pr, K_attributes);
        jdoc_push(pr->a, &parts, jdoc_join(pr->a, sep, &printed));
        if (pr->opts->bracket_spacing) jdoc_push(pr->a, &parts, jsf_S(pr, " "));
    }
    jdoc_push(pr->a, &parts, jsf_S(pr, "}"));
    return jdoc_cat_parts(pr->a, &parts);
}

JsfDoc *jsf_PrintImportDeclaration(JsfPrinter *pr) {
    JsNode *n = jsf_node(pr);
    JsfDoc *kw = jsf_S(pr, "import");
    JsfDoc *kind = NULL;
    if (n->kind.len != 0) {
        JsfDoc *sp = jsf_S(pr, " ");
        kind = jdoc_cat(pr->a, 2, sp, jsf_Sv(pr, n->kind));
    }
    JsfDoc *type = jn_has_ts(n, JS_TS_TYPE_ONLY) ? jsf_S(pr, " type") : NULL;
    JsfDoc *specifiers = jsf_PrintModuleSpecifiers(pr);
    JsfDoc *source = jsf_PrintModuleSource(pr);
    JsfDoc *attributes = jsf_PrintImportAttributes(pr);
    return jdoc_cat(pr->a, 7, kw, kind, type, specifiers, source, attributes, pr->opts->semi ? jsf_S(pr, ";") : NULL);
}

JsfDoc *jsf_PrintExportDeclaration(JsfPrinter *pr) {
    JsNode *n = jsf_node(pr);
    const bool is_default = n->type == JSN_ExportDefaultDeclaration;
    JsfParts parts = {NULL, 0, 0};
    jdoc_push(pr->a, &parts, jsf_PrintDecoratorsBeforeExport(pr));
    jdoc_push(pr->a, &parts, jsf_PrintDeclareToken(pr));
    jdoc_push(pr->a, &parts, jsf_S(pr, "export"));
    jdoc_push(pr->a, &parts, is_default ? jsf_S(pr, " default") : NULL);
    if (HasC(pr, n, JSF_C_DANGLING)) {
        jdoc_push(pr->a, &parts, jsf_S(pr, " "));
        jdoc_push(pr->a, &parts, Dangling(pr));
        if (jsf_NeedsHardlineAfterDanglingComment(pr, n)) jdoc_push(pr->a, &parts, pr->a->hardline);
    }
    if (jn_declaration(n)) {
        jdoc_push(pr->a, &parts, jsf_S(pr, " "));
        jdoc_push(pr->a, &parts, jsf_PrintKey(pr, K_declaration));
    } else {
        if (jn_has_ts(n, JS_TS_TYPE_ONLY)) jdoc_push(pr->a, &parts, jsf_S(pr, " type"));
        if (n->type == JSN_ExportAllDeclaration) {
            jdoc_push(pr->a, &parts, jsf_S(pr, " *"));
            if (jn_exported(n)) {
                jdoc_push(pr->a, &parts, jsf_S(pr, " as "));
                jdoc_push(pr->a, &parts, jsf_PrintKey(pr, K_exported));
            }
        } else {
            jdoc_push(pr->a, &parts, jsf_PrintModuleSpecifiers(pr));
        }
        jdoc_push(pr->a, &parts, jsf_PrintModuleSource(pr));
        jdoc_push(pr->a, &parts, jsf_PrintImportAttributes(pr));
    }
    if (pr->opts->semi) {
        const JsNode *d = jn_declaration(n);
        if (!d || (is_default && d->type != JSN_ClassDeclaration && d->type != JSN_FunctionDeclaration &&
                   d->type != JSN_TSInterfaceDeclaration && d->type != JSN_TSDeclareFunction)) {
            jdoc_push(pr->a, &parts, jsf_S(pr, ";"));
        }
    }
    return jdoc_cat_parts(pr->a, &parts);
}

static bool HasSameLoc(const JsNode *a, const JsNode *b) { return a->start == b->start && a->end == b->end; }

JsfDoc *jsf_PrintModuleSpecifier(JsfPrinter *pr) {
    JsNode *n = jsf_node(pr);
    const bool is_import = n->type == JSN_ImportSpecifier || n->type == JSN_ImportDefaultSpecifier ||
                           n->type == JSN_ImportNamespaceSpecifier;
    const JsfKey left_key = is_import ? K_imported : K_local;
    const JsfKey right_key = is_import ? K_local : K_exported;
    JsNode *left_node = jsf_Child(n, left_key);
    JsNode *right_node = jsf_Child(n, right_key);
    JsfDoc *left = NULL;
    JsfDoc *right = NULL;
    if (n->type == JSN_ImportNamespaceSpecifier) {
        left = jsf_S(pr, "*");
    } else if (left_node) {
        left = jsf_PrintKey(pr, left_key);
    }
    bool shorthand = false;
    if ((n->type == JSN_ImportSpecifier || n->type == JSN_ExportSpecifier) && left_node && right_node) {
        const JsNode *local = jn_local(n);
        // An export's exported name is kept where an import's imported one is.
        const JsNode *other = jn_imported(n);
        if (local->type == other->type && HasSameLoc(local, other)) {
            if (jsf_IsStringLiteral(local)) {
                shorthand = sv_eq(local->str2, other->str2) && sv_eq(jsf_Raw(local), jsf_Raw(other));
            } else if (local->type == JSN_Identifier) {
                shorthand = sv_eq(local->str, other->str);
            }
        }
    }
    if (right_node && !shorthand) right = jsf_PrintKey(pr, right_key);
    const bool kind =
        (n->type == JSN_ImportSpecifier || n->type == JSN_ExportSpecifier) && jn_has_ts(n, JS_TS_TYPE_ONLY);
    return jdoc_cat(pr->a, 4, kind ? jsf_S(pr, "type ") : NULL, left, left && right ? jsf_S(pr, " as ") : NULL,
                    right);
}
