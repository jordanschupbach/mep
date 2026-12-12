// TypeScript dialect (see js_parse_ts.h): expressions -- arrow functions
// and their ambiguities, `as` / `satisfies`, `x!`, `<T>x`, type arguments
// on calls, `new` and tagged templates, instantiation expressions,
// parameters (modifiers, `this`, `?`, annotations) and bodyless methods
// (tsc's parser.ts, "EXPRESSIONS").

#include <string.h>

#include "js_parse_ts.h"

// The virtual next() / nextToken() with C++'s default argument.
#define NEXT(p) JSP_V(p, next)(p, false)

static StrView InternTsOp(StrView op) {
    static const char *const kOps[] = {
        "=",   "+=",  "-=",  "*=",   "/=",  "%=",  "**=", "<<=", ">>=", ">>>=", "|=", "^=", "&=", "||=", "&&=",
        "?\?=", "||",  "&&",  "??",   "|",   "^",   "&",   "==",  "!=",  "===",  "!==", "<", ">", "<=",  ">=",
        "<<",  ">>",  ">>>", "+",    "-",   "*",   "/",   "%",   "**",  "in",   "instanceof", "!", "~", "typeof",
        "void", "delete", "++", "--"};
    for (size_t i = 0; i < sizeof kOps / sizeof kOps[0]; i++)
        if (sv_eq_cstr(op, kOps[i])) return sv_from_cstr(kOps[i]);
    return sv_make(NULL, 0);
}

// tsc's isLeftHandSideExpression, on the ESTree node (`parenthesized`: the
// expression had parentheses around it, which tsc keeps as a node).
static bool IsLeftHandSide(const JsNode *n, bool parenthesized) {
    if (parenthesized) return true;
    switch (n->type) {
    case JSN_MemberExpression:
    case JSN_CallExpression:
    case JSN_NewExpression:
    case JSN_ChainExpression:
    case JSN_JSXElement:
    case JSN_JSXFragment:
    case JSN_TaggedTemplateExpression:
    case JSN_ArrayExpression:
    case JSN_ObjectExpression:
    case JSN_ArrayPattern:
    case JSN_ObjectPattern:
    case JSN_ClassExpression:
    case JSN_FunctionExpression:
    case JSN_Identifier:
    case JSN_PrivateIdentifier:
    case JSN_Literal:
    case JSN_TemplateLiteral:
    case JSN_ThisExpression:
    case JSN_Super:
    case JSN_TSNonNullExpression:
    case JSN_TSInstantiationExpression:
    case JSN_MetaProperty:
    case JSN_ImportExpression:
    case JSN_ParenthesizedExpression:
        return true;
    default:
        return false;
    }
}

// lookAhead body shared by `yield x` / `await x` outside their contexts:
// an operand follows on the same line.
static bool cb_operandFollows(JsParser *p, void *ctx) {
    (void)ctx;
    NEXT(p);
    return (tsp_isIdentOrKeywordToken(p) || p->type == &jt_num || p->type == &jt_string) &&
           !tsp_hasPrecedingLineBreak(p);
}

// ---------------------------------------------------------------- assignment / arrows

// parseMaybeAssign's Restore (a C++ destructor: runs on return and throw).
typedef struct MaybeAssignRestore {
    JspUnwind u;
    bool allow, decorator;
} MaybeAssignRestore;

static void maybeAssignRestore(JsParser *p, JspUnwind *self) {
    MaybeAssignRestore *r = (MaybeAssignRestore *)self;
    p->curAllowArrowReturnType = r->allow;
    p->inDecorator = r->decorator;
}

static JsNode *parseMaybeAssignBody(JsParser *p, JspForInit forInit, JspDestructuringErrors *r,
                                    bool afterLeftParseParenItem, bool allowReturnType) {
    if (tsp_isWord(p, "yield")) {
        if (jsp_inGenerator(p)) return JSP_V(p, parseYield)(p, forInit);
        // tsc: `yield x` outside a generator is still a yield expression
        // (the checker reports it).
        bool looksLikeYield = tsp_lookAhead(p, cb_operandFollows, NULL);
        if (looksLikeYield) return JSP_V(p, parseYield)(p, forInit);
        p->exprAllowed = false;
    }
    if (p->type == &jt_parenL || tsp_isLt(p) || tsp_isWord(p, "async")) {
        JsNode *arrow = tsp_tsTryParseArrow(p, forInit, allowReturnType);
        if (arrow) return arrow;
    }
    int startPos = p->start;
    JsPos sLoc = p->startLoc;
    if (p->type == &jt_parenL || p->type == &jt_name) {
        p->potentialArrowAt = p->start;
        p->potentialArrowInForAwait = forInit == JSP_FORINIT_AWAIT;
    }
    JspDestructuringErrors own = JSP_DESTRUCTURING_INIT;
    if (!r) r = &own;
    JsNode *left = JSP_V(p, parseMaybeConditional)(p, forInit, r);
    if (afterLeftParseParenItem) left = JSP_V(p, parseParenItem)(p, left);
    if (p->type->isAssign) {
        if (!IsLeftHandSide(left, (int)left->ustart > startPos)) return left;
        JsNode *node = jsp_startNodeAt(p, startPos, sLoc);
        node->op = InternTsOp(str_view(&p->value));
        if (p->type == &jt_eq) left = JSP_V(p, toAssignable)(p, left, false, r);
        r->shorthandAssign = -1;
        jn_left(node) = left;
        NEXT(p);
        p->pendingNoArrowReturnType = !allowReturnType;
        jn_right(node) = JSP_V(p, parseMaybeAssign)(p, forInit, NULL, false);
        return jsp_finishNode(p, node, JSN_AssignmentExpression);
    }
    return left;
}

JsNode *tsp_parseMaybeAssign(JsParser *p, JspForInit forInit, JspDestructuringErrors *r, bool afterLeftParseParenItem) {
    JspDepthGuard guard;
    jsp_depth_enter(p, &guard);
    bool allowReturnType = !p->pendingNoArrowReturnType;
    p->pendingNoArrowReturnType = false;
    MaybeAssignRestore restore;
    restore.allow = p->curAllowArrowReturnType;
    restore.decorator = p->inDecorator;
    jsp_unwind_push(p, &restore.u, maybeAssignRestore);
    p->curAllowArrowReturnType = allowReturnType;
    p->inDecorator = false;

    JsNode *result = parseMaybeAssignBody(p, forInit, r, afterLeftParseParenItem, allowReturnType);

    jsp_unwind_pop(p, &restore.u);
    maybeAssignRestore(p, &restore.u);
    jsp_depth_leave(p, &guard);
    return result;
}

// parseYieldExpression: an argument follows when the next token on the same
// line can start an expression (`yield <T>x`).
JsNode *tsp_parseYield(JsParser *p, JspForInit forInit) {
    if (!p->yieldPos) p->yieldPos = p->start;
    JsNode *node = jsp_startNode(p);
    NEXT(p);
    if (!tsp_hasPrecedingLineBreak(p) && (p->type == &jt_star || tsp_tsIsStartOfExpression(p))) {
        jn_set(node, JS_FLAG_DELEGATE, jsp_eat(p, &jt_star));
        jn_argument(node) = JSP_V(p, parseMaybeAssign)(p, forInit, NULL, false);
    } else {
        jn_set(node, JS_FLAG_DELEGATE, false);
        jn_argument(node) = NULL;
    }
    return jsp_finishNode(p, node, JSN_YieldExpression);
}

JsNode *tsp_parseMaybeConditional(JsParser *p, JspForInit forInit, JspDestructuringErrors *r) {
    int startPos = p->start;
    JsPos sLoc = p->startLoc;
    JsNode *expr = JSP_V(p, parseExprOps)(p, forInit, r);
    if (JSP_V(p, checkExpressionErrors)(p, r, false)) return expr;
    if (jsp_eat(p, &jt_question)) {
        JsNode *node = jsp_startNodeAt(p, startPos, sLoc);
        jn_test(node) = expr;
        // tsc: no return type on an arrow function in the true branch
        // unless it is unambiguous (`a ? (x): T => x : y`).
        p->pendingNoArrowReturnType = true;
        jn_consequent(node) = JSP_V(p, parseMaybeAssign)(p, JSP_FORINIT_NO, NULL, false);
        jsp_expect(p, &jt_colon);
        p->pendingNoArrowReturnType = !p->curAllowArrowReturnType;
        jn_alternate(node) = JSP_V(p, parseMaybeAssign)(p, forInit, NULL, false);
        return jsp_finishNode(p, node, JSN_ConditionalExpression);
    }
    return expr;
}

// tryParseParenthesizedArrowFunctionExpression.
typedef struct TryArrowCtx {
    bool allowReturnType;
    JspForInit forInit;
    bool gaveUp, committed;
    JsNode *n;
} TryArrowCtx;

static void cb_tryArrow(JsParser *p, void *vctx) {
    TryArrowCtx *c = (TryArrowCtx *)vctx;
    c->n = tsp_tsParseParenArrow(p, false, c->allowReturnType, c->forInit, &c->gaveUp, &c->committed);
}

JsNode *tsp_tsTryParseArrow(JsParser *p, JspForInit forInit, bool allowReturnType) {
    int at = p->start;
    for (size_t i = 0; i < p->tsNotArrowAt.len; i++)
        if (p->tsNotArrowAt.items[i] == at) return NULL;
    int tri = tsp_tsIsParenthesizedArrow(p);
    if (tri == 0) return NULL;
    TryArrowCtx c;
    c.allowReturnType = allowReturnType;
    c.forInit = forInit;
    c.gaveUp = false;
    c.committed = false;
    c.n = NULL;
    if (tri == 1) return tsp_tsParseParenArrow(p, true, true, forInit, &c.gaveUp, &c.committed);
    TspSave s;
    tsp_tsSave(p, &s);
    JspErr caught;
    if (!jsp_try(p, JSP_EXC_SYNTAX, cb_tryArrow, &c, &caught, NULL)) {
        if (c.committed) {
            tsp_tsRelease(p, &s);
            jsp_throw(p, JSP_EXC_SYNTAX, &caught);
        }
        c.n = NULL;
    }
    if (!c.n || c.gaveUp) {
        tsp_tsRestore(p, &s);
        tsp_tsRelease(p, &s);
        array_push(&p->tsNotArrowAt, at);
        return NULL;
    }
    tsp_tsRelease(p, &s);
    return c.n;
}

static bool cb_nextIsIdent(JsParser *p, void *ctx) {
    (void)ctx;
    NEXT(p);
    return tsp_isIdentToken(p);
}

static int isParenthesizedArrowWorker(JsParser *p) {
    if (tsp_isWord(p, "async")) {
        NEXT(p);
        if (tsp_hasPrecedingLineBreak(p)) return 0;
        if (p->type != &jt_parenL && !tsp_isLt(p)) return 0;
    }
    bool paren = p->type == &jt_parenL;
    if (!paren) tsp_reReadLtAsRelational(p);
    NEXT(p);
    if (paren) {
        if (p->type == &jt_parenR) {
            NEXT(p);
            return p->type == &jt_arrow || p->type == &jt_colon || p->type == &jt_braceL ? 1 : 0;
        }
        if (p->type == &jt_bracketL || p->type == &jt_braceL) return 2;
        if (p->type == &jt_ellipsis) return 1;
        if (tsp_isModifierToken(p) && !tsp_isWord(p, "async")) {
            bool identNext = tsp_lookAhead(p, cb_nextIsIdent, NULL);
            if (identNext) {
                NEXT(p);
                return tsp_isWord(p, "as") ? 0 : 1;
            }
        }
        if (!tsp_isIdentToken(p) && p->type != &jt__this) return 0;
        NEXT(p);
        if (p->type == &jt_colon) return 1;
        if (p->type == &jt_question) {
            NEXT(p);
            return p->type == &jt_colon || p->type == &jt_comma || p->type == &jt_eq || p->type == &jt_parenR ? 1 : 0;
        }
        if (p->type == &jt_comma || p->type == &jt_eq || p->type == &jt_parenR) return 2;
        return 0;
    }
    if (!tsp_isIdentToken(p) && p->type != &jt__const) return 0;
    if (!p->tsx) return 2;
    // JSX: `<T,>` / `<T extends U>` / `<T = U>` start an arrow
    // function, anything else is an element.
    if (p->type == &jt__const) NEXT(p);
    NEXT(p);
    if (p->type == &jt__extends) {
        NEXT(p);
        if (p->type == &jt_eq || (p->type == &jt_relational && jsp_value_is(p, ">")) || p->type == &jt_jsxTagEnd ||
            p->type == &jt_slash || p->type == &jt_regexp || tsp_isGtStart(p))
            return 0;
        return 1;
    }
    return p->type == &jt_comma || p->type == &jt_eq ? 1 : 0;
}

static void cb_isParenthesizedArrow(JsParser *p, void *ctx) { *(int *)ctx = isParenthesizedArrowWorker(p); }

// isParenthesizedArrowFunctionExpression (a lookahead).
int tsp_tsIsParenthesizedArrow(JsParser *p) {
    TspSave s;
    tsp_tsSave(p, &s);
    int result = 0;
    if (!jsp_try(p, JSP_EXC_SYNTAX, cb_isParenthesizedArrow, &result, NULL, NULL)) result = 0;
    tsp_tsRestore(p, &s);
    tsp_tsRelease(p, &s);
    return result;
}

void tsp_tsBlockContext(JsParser *p) {
    if (p->type == &jt_braceL && p->context.len && array_last(&p->context) == &jc_b_expr)
        array_last(&p->context) = &jc_b_stat;
}

JsNode *tsp_tsParseParenArrow(JsParser *p, bool allowAmbiguity, bool allowReturnType, JspForInit forInit,
                              bool *gaveUp, bool *committed) {
    JsNode *node = jsp_startNode(p);
    bool isAsync = false;
    if (tsp_isWord(p, "async")) {
        NEXT(p);
        isAsync = true;
    }
    jsp_initFunction(p, node);
    jn_set(node, JS_FLAG_ASYNC, isAsync);
    int oldYieldPos = p->yieldPos, oldAwaitPos = p->awaitPos, oldAwaitIdentPos = p->awaitIdentPos;
    p->yieldPos = 0;
    p->awaitPos = 0;
    p->awaitIdentPos = 0;
    jsp_enterScope(p, SCOPE_FUNCTION | SCOPE_ARROW | (isAsync ? SCOPE_ASYNC : 0));
    jn_typeParameters(node) = tsp_tsTryParseTypeParameters(p);
    if (p->type != &jt_parenL) {
        if (!allowAmbiguity) {
            *gaveUp = true;
            return NULL;
        }
        jsp_unexpected(p, -1);
    }
    NEXT(p);
    JsNodeVec params = tsp_tsParseParamList(p, &jt_parenR, !allowAmbiguity, gaveUp);
    if (*gaveUp) return NULL;
    jn_params(node) = jsp_list(p, &params);
    bool hasReturnColon = p->type == &jt_colon;
    jn_returnType(node) = tsp_tsParseReturnType(p, false, false);
    if (!allowAmbiguity && p->type != &jt_arrow && p->type != &jt_braceL) {
        *gaveUp = true;
        return NULL;
    }
    if (allowReturnType || !hasReturnColon) *committed = true;
    if (p->type == &jt_braceL)
        jsp_raiseRecoverable(p, p->start, SV_LIT("Unexpected token"));  // tsc: '=>' expected
    else
        jsp_expect(p, &jt_arrow);
    if (p->type == &jt_braceL) {
        tsp_tsBlockContext(p);
    } else {
        p->pendingNoArrowReturnType = !allowReturnType;
    }
    JSP_V(p, parseFunctionBody)(p, node, true, false, forInit);
    p->pendingNoArrowReturnType = false;
    p->yieldPos = oldYieldPos;
    p->awaitPos = oldAwaitPos;
    p->awaitIdentPos = oldAwaitIdentPos;
    if (!allowReturnType && hasReturnColon && p->type != &jt_colon) {
        *gaveUp = true;
        return NULL;
    }
    return jsp_finishNode(p, node, JSN_ArrowFunctionExpression);
}

bool tsp_shouldParseArrow(JsParser *p, JsNodeVec *exprList) {
    (void)p;
    (void)exprList;
    return false;
}
bool tsp_shouldParseAsyncArrow(JsParser *p) {
    (void)p;
    return false;
}

// ---------------------------------------------------------------- parameters

JsNodeVec tsp_parseBindingList(JsParser *p, const JsTokenType *close, bool allowEmpty, bool allowTrailingComma,
                               bool allowModifiers) {
    if (allowModifiers) {
        bool gaveUp = false;
        return tsp_tsParseParamList(p, close, false, &gaveUp);
    }
    // An array binding pattern (parseArrayBindingElement): a rest element
    // anywhere, with an initializer, a trailing comma after it -- all the
    // checker's to report.
    (void)allowTrailingComma;
    JsNodeVec elts = JSP_NVEC_INIT;
    bool first = true;
    while (!jsp_eat(p, close)) {
        if (!first) {
            jsp_expect(p, &jt_comma);
            if (jsp_eat(p, close)) break;
        }
        first = false;
        if (allowEmpty && p->type == &jt_comma) {
            jsp_nvec_push(p, &elts, NULL);
            continue;
        }
        if (p->type == &jt_ellipsis) {
            JsNode *rest = jsp_startNode(p);
            NEXT(p);
            int s = p->start;
            JsPos sl = p->startLoc;
            JsNode *arg = JSP_V(p, parseBindingAtom)(p);
            if (p->type == &jt_eq) arg = JSP_V(p, parseMaybeDefault)(p, s, sl, arg);
            jn_argument(rest) = arg;
            jsp_nvec_push(p, &elts, jsp_finishNode(p, rest, JSN_RestElement));
            continue;
        }
        jsp_nvec_push(p, &elts, JSP_V(p, parseMaybeDefault)(p, p->start, p->startLoc, NULL));
    }
    return elts;
}

JsNodeVec tsp_tsParseParamList(JsParser *p, const JsTokenType *close, bool speculative, bool *gaveUp) {
    JsNodeVec elts = JSP_NVEC_INIT;
    bool first = true;
    while (!jsp_eat(p, close)) {
        if (!first) {
            jsp_expect(p, &jt_comma);
            if (jsp_eat(p, close)) break;
        }
        first = false;
        JsNode *param = tsp_tsParseParam(p, speculative, gaveUp);
        if (*gaveUp) {
            JsNodeVec none = JSP_NVEC_INIT;
            return none;
        }
        jsp_nvec_push(p, &elts, param);
    }
    return elts;
}

// parseParameterWorker.
static JsNode *tsParseParamBody(JsParser *p, bool speculative, bool *gaveUp) {
    int s = p->start;
    JsPos sl = p->startLoc;
    TspMods m;
    tsp_mods_init(&m);
    tsp_tsParseModifiers(p, &m, true, false, false);
    if (p->type == &jt__this) {
        if (m.start >= 0)
            JSP_V(p, raiseRecoverable)(p, s, SV_LIT("Neither decorators nor modifiers may be applied to 'this' parameters"));
        JsNode *id = jsp_startNode(p);
        id->str = SV_LIT("this");
        NEXT(p);
        jsp_finishNode(p, id, JSN_Identifier);
        if (p->type == &jt_colon) {
            jn_typeAnnotation(id) = tsp_tsParseTypeAnnotation(p);
            tsp_extendTo(p, id);
        }
        return id;
    }
    JsNode *rest = NULL;
    if (p->type == &jt_ellipsis) {
        // typescript-estree: a rest parameter starts at its decorators/modifiers
        rest = m.start < 0 ? jsp_startNode(p) : jsp_startNodeAt(p, s, sl);
        NEXT(p);
    }
    if (speculative &&
        !((p->type == &jt_name && !jsp_value_is(p, "enum")) || p->type == &jt_bracketL || p->type == &jt_braceL)) {
        *gaveUp = true;
        return NULL;
    }
    JsNode *target = JSP_V(p, parseBindingAtom)(p);
    JsNode *node = target;
    bool optional = jsp_eat(p, &jt_question);
    JsNode *ann = tsp_tsTryParseTypeAnnotation(p);
    if (rest) {
        jn_argument(rest) = target;
        jn_typeAnnotation(rest) = ann;
        if (optional) jn_set_ts(rest, JS_TS_OPTIONAL, true);
        node = jsp_finishNode(p, rest, JSN_RestElement);
    } else {
        if (optional) jn_set_ts(target, JS_TS_OPTIONAL, true);
        if (ann) jn_typeAnnotation(target) = ann;
        if (optional || ann) tsp_extendTo(p, target);
    }
    if (p->type == &jt_eq) {
        NEXT(p);
        JsNode *ap = jsp_startNodeAt(p, (int)node->ustart, node->loc_start);
        jn_left(ap) = node;
        jn_right(ap) = JSP_V(p, parseMaybeAssign)(p, JSP_FORINIT_NO, NULL, false);
        node = jsp_finishNode(p, ap, JSN_AssignmentPattern);
    }
    if (m.access.len != 0 || m.readonly_ || m.override_ || m.static_ || m.exp) {
        JsNode *pp = jsp_startNodeAt(p, s, sl);
        jn_parameter(pp) = node;
        pp->accessibility = m.access;
        if (m.readonly_) jn_set_ts(pp, JS_TS_READONLY, true);
        if (m.override_) jn_set_ts(pp, JS_TS_OVERRIDE, true);
        if (m.static_) jn_set_ts(pp, JS_TS_STATIC, true);
        jn_decorators(pp) = jsp_list(p, &m.decorators);
        return jsp_finishNode(p, pp, JSN_TSParameterProperty);
    }
    if (m.decorators.len != 0) jn_decorators(node) = jsp_list(p, &m.decorators);
    return node;
}

JsNode *tsp_tsParseParam(JsParser *p, bool speculative, bool *gaveUp) {
    JspDepthGuard guard;
    jsp_depth_enter(p, &guard);
    JsNode *r = tsParseParamBody(p, speculative, gaveUp);
    jsp_depth_leave(p, &guard);
    return r;
}

JsNode *tsp_parseAssignableListItem(JsParser *p, bool allowModifiers) {
    return jsp_parseAssignableListItem(p, allowModifiers);
}
JsNode *tsp_parseBindingListItem(JsParser *p, JsNode *param) {
    (void)p;
    return param;
}
JsNode *tsp_parseBindingAtom(JsParser *p) { return jsp_parseBindingAtom(p); }

// tsc doesn't check assignment targets in the parser; only the shape
// changes (ESTree's patterns).
JsNode *tsp_toAssignable(JsParser *p, JsNode *node, bool isBinding, JspDestructuringErrors *r) {
    (void)r;
    if (!node) return node;
    switch (node->type) {
    case JSN_ObjectExpression:
        node->type = JSN_ObjectPattern;
        for (uint32_t i = 0; i < jn_properties(node).count; i++)
            JSP_V(p, toAssignable)(p, jn_properties(node).items[i], isBinding, NULL);
        break;
    case JSN_Property:
        if (sv_eq_cstr(node->kind, "init") && !jn_has(node, JS_FLAG_METHOD))
            JSP_V(p, toAssignable)(p, jn_value(node), isBinding, NULL);
        break;
    case JSN_ArrayExpression:
        node->type = JSN_ArrayPattern;
        JSP_V(p, toAssignableList)(p, jn_elements(node).items, jn_elements(node).count, isBinding);
        break;
    case JSN_SpreadElement:
        node->type = JSN_RestElement;
        JSP_V(p, toAssignable)(p, jn_argument(node), isBinding, NULL);
        break;
    case JSN_AssignmentExpression:
        if (sv_eq_cstr(node->op, "=")) {
            node->type = JSN_AssignmentPattern;
            node->op = sv_make(NULL, 0);
            JSP_V(p, toAssignable)(p, jn_left(node), isBinding, NULL);
        }
        break;
    case JSN_ParenthesizedExpression:
        JSP_V(p, toAssignable)(p, jn_expression(node), isBinding, NULL);
        break;
    default:
        break;
    }
    return node;
}

void tsp_toAssignableList(JsParser *p, JsNode **items, size_t n, bool isBinding) {
    for (size_t i = 0; i < n; ++i)
        if (items[i]) JSP_V(p, toAssignable)(p, items[i], isBinding, NULL);
}

JsNode *tsp_parseForIn(JsParser *p, JsNode *node, JsNode *init) {
    // tsc leaves `for (var x = 1 in o)` to the checker.
    bool isForIn = p->type == &jt__in;
    NEXT(p);
    jn_left(node) = init;
    jn_right(node) = isForIn ? JSP_V(p, parseExpression)(p, JSP_FORINIT_NO, NULL)
                             : JSP_V(p, parseMaybeAssign)(p, JSP_FORINIT_NO, NULL, false);
    jsp_expect(p, &jt_parenR);
    jn_body(node) = JSP_V(p, parseStatement)(p, "for", false, NULL);
    jsp_exitScope(p);
    p->labels.len--;
    return jsp_finishNode(p, node, isForIn ? JSN_ForInStatement : JSN_ForOfStatement);
}

// ---------------------------------------------------------------- binary / unary

bool tsp_tsIsBinaryOperator(JsParser *p) {
    return (p->type->binop >= 0 && p->type != &jt_jsxTagStart) || tsp_isWord(p, "as") || tsp_isWord(p, "satisfies");
}

bool tsp_tsIsStartOfExpression(JsParser *p) {
    if (p->type->startsExpr) return true;
    if (p->type == &jt_relational && jsp_value_is(p, "<")) return true;
    if (p->type == &jt_at || p->type == &jt_slash || p->type == &jt_regexp ||
        (p->type == &jt_assign && jsp_value_is(p, "/=")))
        return true;
    return tsp_tsIsBinaryOperator(p);
}

JsNode *tsp_parseExprOp(JsParser *p, JsNode *left, int leftStartPos, JsPos leftStartLoc, int minPrec,
                        JspForInit forInit) {
    for (;;) {
        if ((tsp_isWord(p, "as") || tsp_isWord(p, "satisfies")) && !tsp_hasPrecedingLineBreak(p)) {
            int prec = jt_relational.binop;
            if (prec <= minPrec) return left;
            bool isAs = tsp_isWord(p, "as");
            NEXT(p);
            JsNode *node = jsp_startNodeAt(p, leftStartPos, leftStartLoc);
            jn_expression(node) = left;
            jn_typeAnnotation(node) = tsp_tsParseTypeInContext(p, false);
            left = jsp_finishNode(p, node, isAs ? JSN_TSAsExpression : JSN_TSSatisfiesExpression);
            continue;
        }
        int prec = p->type->binop;
        if (prec < 0 || p->type == &jt_jsxTagStart || (forInit != JSP_FORINIT_NO && p->type == &jt__in) ||
            prec <= minPrec)
            return left;
        bool logical = p->type == &jt_logicalOR || p->type == &jt_logicalAND;
        bool coalesce = p->type == &jt_coalesce;
        if (coalesce) prec = jt_logicalAND.binop;
        bool rightAssoc = p->type == &jt_starstar;
        // (C++ copied the value and interned it after; interning is pure)
        StrView op = InternTsOp(str_view(&p->value));
        NEXT(p);
        int startPos = p->start;
        JsPos sLoc = p->startLoc;
        JsNode *right = JSP_V(p, parseExprOp)(p, JSP_V(p, parseMaybeUnary)(p, NULL, false, false, forInit), startPos,
                                              sLoc, rightAssoc ? prec - 1 : prec, forInit);
        left = jsp_buildBinary(p, leftStartPos, leftStartLoc, left, right, op, logical || coalesce);
    }
}

// tsc's `<T>x` (TypeAssertion; .ts only).
JsNode *tsp_tsParseTypeAssertion(JsParser *p, JspForInit forInit) {
    JsNode *node = jsp_startNode(p);
    NEXT(p);  // <
    jn_typeAnnotation(node) = tsp_tsParseTypeInContext(p, false);
    tsp_expectGt(p);
    jn_expression(node) = JSP_V(p, parseMaybeUnary)(p, NULL, false, true, forInit);
    return jsp_finishNode(p, node, JSN_TSTypeAssertion);
}

static bool awaitHere(JsParser *p) {
    if (!tsp_isWord(p, "await")) return false;
    if (tsp_tsInAwaitContext(p)) return true;
    // tsc: `await x` outside an async function is still an await
    // expression (the checker reports it).
    return tsp_lookAhead(p, cb_operandFollows, NULL);
}

static JsNode *parseMaybeUnaryBody(JsParser *p, JspDestructuringErrors *r, bool sawUnary, bool incDec,
                                   JspForInit forInit) {
    int startPos = p->start;
    JsPos sLoc = p->startLoc;
    JsNode *expr;
    bool unary = false;
    if (!p->tsx && p->type == &jt_relational && jsp_value_is(p, "<")) {
        expr = tsp_tsParseTypeAssertion(p, forInit);
        unary = true;
    } else if (awaitHere(p)) {
        if (!p->awaitPos) p->awaitPos = p->start;
        JsNode *node = jsp_startNode(p);
        NEXT(p);
        jn_argument(node) = JSP_V(p, parseMaybeUnary)(p, NULL, true, true, forInit);
        expr = jsp_finishNode(p, node, JSN_AwaitExpression);
        unary = true;
    } else if (p->type->prefix) {
        JsNode *node = jsp_startNode(p);
        bool update = p->type == &jt_incDec;
        node->op = InternTsOp(str_view(&p->value));
        jn_set(node, JS_FLAG_PREFIX, true);
        NEXT(p);
        // tsc parseUpdateExpression: `++` / `--` take a left-hand-side
        // expression (`++ ++x`, `++x++` are errors)
        jn_argument(node) = update ? JSP_V(p, parseExprSubscripts)(p, NULL, forInit)
                                   : JSP_V(p, parseMaybeUnary)(p, NULL, true, true, forInit);
        expr = jsp_finishNode(p, node, update ? JSN_UpdateExpression : JSN_UnaryExpression);
        unary = !update;
    } else {
        expr = JSP_V(p, parseExprSubscripts)(p, r, forInit);
        if (JSP_V(p, checkExpressionErrors)(p, r, false)) return expr;
        if (p->type->postfix && !jsp_canInsertSemicolon(p)) {
            JsNode *node = jsp_startNodeAt(p, startPos, sLoc);
            node->op = InternTsOp(str_view(&p->value));
            jn_set(node, JS_FLAG_PREFIX, false);
            jn_argument(node) = expr;
            NEXT(p);
            expr = jsp_finishNode(p, node, JSN_UpdateExpression);
        }
    }
    (void)sawUnary;
    if (!incDec && p->type == &jt_starstar) {
        // tsc: "An unary expression with the '-' operator is not allowed in
        // the left-hand side of an exponentiation expression."
        if (unary) jsp_raiseRecoverable(p, startPos, SV_LIT("Unexpected token"));
        NEXT(p);
        return jsp_buildBinary(p, startPos, sLoc, expr, JSP_V(p, parseMaybeUnary)(p, NULL, false, false, forInit),
                               SV_LIT("**"), false);
    }
    return expr;
}

JsNode *tsp_parseMaybeUnary(JsParser *p, JspDestructuringErrors *r, bool sawUnary, bool incDec, JspForInit forInit) {
    JspDepthGuard guard;
    jsp_depth_enter(p, &guard);
    JsNode *res = parseMaybeUnaryBody(p, r, sawUnary, incDec, forInit);
    jsp_depth_leave(p, &guard);
    return res;
}

// ---------------------------------------------------------------- member / call

// parseTypeArgumentsInExpression (run under tryParse).
JsNode *tsp_tsParseTypeArgumentsInExpression(JsParser *p) {
    if (!tsp_isLt(p)) return NULL;
    JsNode *node = jsp_startNode(p);
    tsp_reReadLtAsRelational(p);
    NEXT(p);
    JsNodeVec params = JSP_NVEC_INIT;
    bool savedType = p->inType;
    p->inType = true;
    bool first = true;
    while (!tsp_isGtStart(p)) {
        if (!first) {
            jsp_expect(p, &jt_comma);
            if (tsp_isGtStart(p)) break;
        }
        first = false;
        jsp_nvec_push(p, &params, tsp_tsParseTypeInContext(p, false));
    }
    p->inType = savedType;
    if (!(p->type == &jt_relational && jsp_value_is(p, ">"))) return NULL;
    jn_params(node) = jsp_list(p, &params);
    // The token after `>` is read as after an expression.
    p->exprAllowed = false;
    NEXT(p);
    jsp_finishNodeAt(p, node, JSN_TSTypeParameterInstantiation, p->lastTokEnd, p->lastTokEndLoc);
    return tsp_tsCanFollowTypeArgumentsInExpression(p) ? node : NULL;
}

bool tsp_tsCanFollowTypeArgumentsInExpression(JsParser *p) {
    if (p->type == &jt_parenL || p->type == &jt_backQuote) return true;
    if ((p->type == &jt_relational && (jsp_value_is(p, "<") || jsp_value_is(p, ">"))) ||
        p->type == &jt_jsxTagStart || p->type == &jt_plusMin)
        return false;
    return tsp_hasPrecedingLineBreak(p) || tsp_tsIsBinaryOperator(p) || !tsp_tsIsStartOfExpression(p);
}

static bool cb_nextIsLt(JsParser *p, void *ctx) {
    (void)ctx;
    NEXT(p);
    return tsp_isLt(p);
}

static JsNode *cb_typeArgsInExpr(JsParser *p, void *ctx) {
    (void)ctx;
    return tsp_tsParseTypeArgumentsInExpression(p);
}

static bool cb_privAfterQuestionDot(JsParser *p, void *ctx) {
    NEXT(p);
    if (p->type == &jt_privateId) *(int *)ctx = p->start;
    return true;
}

static JsNodeList parseCallArgs(JsParser *p) {
    JsNodeVec args = JSP_V(p, parseExprList)(p, &jt_parenR, true, false, NULL);
    return jsp_list(p, &args);
}

JsNode *tsp_parseSubscript(JsParser *p, JsNode *base, int startPos, JsPos sLoc, bool noCalls, bool maybeAsyncArrow,
                           bool optionalChained, JspForInit forInit) {
    // x!
    if (p->type == &jt_prefix && jsp_value_is(p, "!") && !tsp_hasPrecedingLineBreak(p)) {
        p->exprAllowed = false;
        NEXT(p);
        JsNode *node = jsp_startNodeAt(p, startPos, sLoc);
        jn_expression(node) = base;
        return jsp_finishNode(p, node, JSN_TSNonNullExpression);
    }
    // a?.`x` and a?.b`x`: tsc parses them (the checker rejects them)
    if (p->type == &jt_backQuote && optionalChained) {
        JsNode *node = jsp_startNodeAt(p, startPos, sLoc);
        jn_tag(node) = base;
        jn_quasi(node) = JSP_V(p, parseTemplate)(p, true);
        return jsp_finishNode(p, node, JSN_TaggedTemplateExpression);
    }
    if (p->type == &jt_questionDot && tsp_peekIs(p, &jt_backQuote)) {
        NEXT(p);
        JsNode *node = jsp_startNodeAt(p, startPos, sLoc);
        jn_tag(node) = base;
        jn_quasi(node) = JSP_V(p, parseTemplate)(p, true);
        return jsp_finishNode(p, node, JSN_TaggedTemplateExpression);
    }
    // a?.<T>(x)
    if (p->type == &jt_questionDot) {
        bool ltNext = tsp_lookAhead(p, cb_nextIsLt, NULL);
        if (ltNext) {
            if (noCalls) jsp_raise(p, p->start, SV_LIT("Optional chaining cannot appear in the callee of new expressions"));
            NEXT(p);
            JsNode *targs = tsp_tryParse(p, cb_typeArgsInExpr, NULL);
            if (p->type == &jt_backQuote) {
                JsNode *node = jsp_startNodeAt(p, startPos, sLoc);
                jn_tag(node) = base;
                jn_typeArguments(node) = targs;
                jn_quasi(node) = JSP_V(p, parseTemplate)(p, true);
                return jsp_finishNode(p, node, JSN_TaggedTemplateExpression);
            }
            if (!targs && p->type != &jt_parenL) jsp_unexpected(p, -1);
            jsp_expect(p, &jt_parenL);
            JsNode *node = jsp_startNodeAt(p, startPos, sLoc);
            jn_callee(node) = base;
            jn_arguments(node) = parseCallArgs(p);
            jn_typeArguments(node) = targs;
            jn_set(node, JS_FLAG_OPTIONAL, true);
            return jsp_finishNode(p, node, JSN_CallExpression);
        }
    }
    // f<T>(x), f<T>`...`, f<T>
    if (tsp_isLt(p)) {
        JsNode *targs = tsp_tryParse(p, cb_typeArgsInExpr, NULL);
        if (targs) {
            if (!noCalls && p->type == &jt_parenL) {
                NEXT(p);
                JsNode *node = jsp_startNodeAt(p, startPos, sLoc);
                jn_callee(node) = base;
                jn_arguments(node) = parseCallArgs(p);
                jn_typeArguments(node) = targs;
                jn_set(node, JS_FLAG_OPTIONAL, false);
                return jsp_finishNode(p, node, JSN_CallExpression);
            }
            if (p->type == &jt_backQuote) {
                JsNode *node = jsp_startNodeAt(p, startPos, sLoc);
                jn_tag(node) = base;
                jn_typeArguments(node) = targs;
                jn_quasi(node) = JSP_V(p, parseTemplate)(p, true);
                return jsp_finishNode(p, node, JSN_TaggedTemplateExpression);
            }
            JsNode *node = jsp_startNodeAt(p, startPos, sLoc);
            jn_expression(node) = base;
            jn_typeArguments(node) = targs;
            return jsp_finishNode(p, node, JSN_TSInstantiationExpression);
        }
    }
    // (a parenthesized one, `(f<T>).x`, is fine)
    if (base->type == JSN_TSInstantiationExpression && p->type == &jt_dot && (int)base->uend == p->lastTokEnd)
        jsp_raiseRecoverable(p, (int)jn_typeArguments(base)->ustart,
                             SV_LIT("An instantiation expression cannot be followed by a property access"));
    if (p->type == &jt_questionDot) {
        int privAt = -1;
        tsp_lookAhead(p, cb_privAfterQuestionDot, &privAt);
        if (privAt >= 0)
            JSP_V(p, raiseRecoverable)(p, privAt, SV_LIT("An optional chain cannot contain private identifiers"));
    }
    // `@a[b]` in a decorator: the `[` starts a computed member name
    if (p->inDecorator && p->type == &jt_bracketL) return base;
    return jsp_parseSubscript(p, base, startPos, sLoc, noCalls, maybeAsyncArrow, optionalChained, forInit);
}

static bool cb_asyncNotArrow(JsParser *p, void *ctx) {
    (void)ctx;
    NEXT(p);
    if (p->type != &jt_name || tsp_hasPrecedingLineBreak(p)) return false;
    NEXT(p);
    return p->type != &jt_arrow;
}

JsNode *tsp_parseExprAtom(JsParser *p, JspDestructuringErrors *r, JspForInit forInit, bool forNew) {
    if (p->tsx && p->type == &jt_relational && jsp_value_is(p, "<")) {
        // tsc rescans: a `<` read as an operator (after `x\n` ended the
        // previous statement by ASI) starts a JSX element here.
        p->pos = p->start;
        p->exprAllowed = true;
        JSP_V(p, nextToken)(p);
    }
    if (p->type == &jt_at) return tsp_tsParseDecoratedClassExpression(p);
    if (p->type == &jt_privateId) return JSP_V(p, parsePrivateIdent)(p);  // `#x in o`, and anywhere for the checker
    if (p->type == &jt__super) {
        // tsc: `super` must be followed by `(`, `.` or `[` (where it may be
        // is the checker's business)
        JsNode *node = jsp_startNode(p);
        NEXT(p);
        if (p->type != &jt_dot && p->type != &jt_bracketL && p->type != &jt_parenL && !tsp_isLt(p))
            jsp_unexpected(p, -1);
        if (tsp_isLt(p)) JSP_V(p, raiseRecoverable)(p, p->start, SV_LIT("'super' may not use type arguments"));
        return jsp_finishNode(p, node, JSN_Super);
    }
    if (tsp_isWord(p, "async") && !p->containsEsc && tsp_lookAhead(p, cb_asyncNotArrow, NULL)) {
        // tsc: `async x` not followed by `=>` leaves `async` an identifier
        // (`for (async of xs)`)
        return JSP_V(p, parseIdent)(p, false);
    }
    if (p->type == &jt_name && p->potentialArrowAt == p->start && !p->containsEsc && !jsp_value_is(p, "async")) {
        // `x => y`, also with a line break before the `=>` (the checker's error)
        bool arrowNext = tsp_peekIs(p, &jt_arrow);
        if (arrowNext) {
            int s = p->start;
            JsPos sl = p->startLoc;
            JsNodeVec params = JSP_NVEC_INIT;
            jsp_nvec_push(p, &params, JSP_V(p, parseIdent)(p, false));
            NEXT(p);  // =>
            p->pendingNoArrowReturnType = !p->curAllowArrowReturnType;
            return JSP_V(p, parseArrowExpression)(p, jsp_startNodeAt(p, s, sl), &params, false, forInit);
        }
    }
    if (p->type == &jt__function) {
        // the name of a function expression is a binding identifier even
        // when it is `yield` / `await`
        JsNode *node = jsp_startNode(p);
        NEXT(p);
        return tsp_tsParseFunctionTs(p, node, false, false, false, false);
    }
    return jsxp_parseExprAtom(p, r, forInit, forNew);
}

bool tsp_tsInAwaitContext(JsParser *p) {
    for (size_t i = p->scopeStack.len; i-- > 0;) {
        int flags = p->scopeStack.items[i].flags;
        if (flags & SCOPE_CLASS_STATIC_BLOCK) return true;
        if (flags & SCOPE_CLASS_FIELD_INIT) return false;
        if (flags & SCOPE_FUNCTION) return (flags & SCOPE_ASYNC) > 0;
    }
    p->sawTopLevelAwait = true;
    return p->topLevelAwait;
}

static bool cb_importCall(JsParser *p, void *ctx) {
    (void)ctx;
    NEXT(p);
    return p->type == &jt_parenL || tsp_isLt(p);
}

// tsc: `import(...)` is a call -- any arguments (spread, none, three) and
// type arguments are the checker's to reject.
JsNode *tsp_parseExprImport(JsParser *p, bool forNew) {
    bool call = tsp_lookAhead(p, cb_importCall, NULL);
    if (!call || forNew) return jsp_parseExprImport(p, forNew);
    JsNode *node = jsp_startNode(p);
    NEXT(p);
    if (tsp_isLt(p)) {
        jn_typeArguments(node) = tsp_tryParse(p, cb_typeArgsInExpr, NULL);
        if (!jn_typeArguments(node)) {
            // `import < a > b`: comparisons (tsc parses `import` as an
            // expression and leaves it to the checker)
            JsPos importEnd = node->loc_start;
            importEnd.column += 6;
            node->str = SV_LIT("import");
            return jsp_finishNodeAt(p, node, JSN_Identifier, (int)node->ustart + 6, importEnd);
        }
    }
    if (p->type != &jt_parenL && jn_typeArguments(node)) {
        // `import<T>`: an instantiation of `import` (the checker's error)
        JsPos importEnd = node->loc_start;
        importEnd.column += 6;
        JsNode *id = jsp_startNodeAt(p, (int)node->ustart, node->loc_start);
        id->str = SV_LIT("import");
        id = jsp_finishNodeAt(p, id, JSN_Identifier, (int)node->ustart + 6, importEnd);
        JsNode *inst = jsp_startNodeAt(p, (int)node->ustart, node->loc_start);
        jn_expression(inst) = id;
        jn_typeArguments(inst) = jn_typeArguments(node);
        return jsp_finishNode(p, inst, JSN_TSInstantiationExpression);
    }
    jsp_expect(p, &jt_parenL);
    JsNodeVec args = JSP_V(p, parseExprList)(p, &jt_parenR, true, false, NULL);
    jn_source(node) = args.len > 0 ? args.items[0] : NULL;
    jn_options(node) = args.len > 1 ? args.items[1] : NULL;
    jn_set(node, JS_FLAG_HAS_OPTIONS, true);
    return jsp_finishNode(p, node, JSN_ImportExpression);
}

static bool cb_asyncModifier(JsParser *p, void *ctx) {
    (void)ctx;
    NEXT(p);
    if (tsp_hasPrecedingLineBreak(p)) return false;
    if (!tsp_isIdentOrKeywordToken(p) && p->type != &jt_string && p->type != &jt_num) return false;
    NEXT(p);
    return p->type == &jt_colon;
}

// Object literal members may carry modifiers and decorators in tsc's parser
// (`{ public a: 1 }`); the checker rejects them.
JsNode *tsp_parseProperty(JsParser *p, bool isPattern, JspDestructuringErrors *r) {
    int modStart = -1;
    JsPos modLoc = {1, 0};
    // `async` is a modifier here only before a `key:` (`{ async a: 1 }`);
    // else it is the base parser's (async methods, a key named async)
    bool asyncModifier = tsp_isWord(p, "async") && tsp_lookAhead(p, cb_asyncModifier, NULL);
    if (!isPattern &&
        (p->type == &jt_at || asyncModifier || (tsp_isModifierToken(p) && !tsp_isWord(p, "async")))) {
        TspMods m;
        tsp_mods_init(&m);
        modStart = p->start;
        modLoc = p->startLoc;
        tsp_tsParseModifiers(p, &m, true, false, false);
        if (m.start < 0) modStart = -1;
    }
    if (isPattern && p->type == &jt_ellipsis) {
        // tsc parseObjectBindingElement: `...name` or `...key: target`
        JsNode *prop = jsp_startNode(p);
        NEXT(p);
        bool ident = tsp_isIdentToken(p);
        JsNode *holder = jsp_startNode(p);
        JsNode *key = JSP_V(p, parsePropertyName)(p, holder);
        if (ident && p->type != &jt_colon) {
            jn_argument(prop) = key;
        } else {
            // the checker's error; typescript-estree keeps the key
            jsp_expect(p, &jt_colon);
            JSP_V(p, parseBindingAtom)(p);
            jn_argument(prop) = key;
        }
        return jsp_finishNode(p, prop, JSN_RestElement);
    }
    JsNode *prop = jsp_parseProperty(p, isPattern, r);
    if (modStart >= 0) {
        // typescript-estree: the member's range includes its modifiers
        prop->ustart = (uint32_t)modStart;
        prop->loc_start = modLoc;
        prop->start = js_parse_byte_offset(p->out, prop->ustart);
    }
    return prop;
}

JsNode *tsp_parsePropertyName(JsParser *p, JsNode *prop) {
    if (p->type == &jt_privateId) {
        jn_set(prop, JS_FLAG_COMPUTED, false);
        return jn_key(prop) = JSP_V(p, parsePrivateIdent)(p);
    }
    if (jsp_eat(p, &jt_bracketL)) {
        // tsc parseComputedPropertyName: a full Expression (`[a, b]: 1`)
        jn_set(prop, JS_FLAG_COMPUTED, true);
        jn_key(prop) = JSP_V(p, parseExpression)(p, JSP_FORINIT_NO, NULL);
        jsp_expect(p, &jt_bracketR);
        return jn_key(prop);
    }
    return jsp_parsePropertyName(p, prop);
}

JsNode *tsp_tsParseDecoratedClassExpression(JsParser *p) {
    int s = p->start;
    JsPos sl = p->startLoc;
    TspMods m;
    tsp_mods_init(&m);
    tsp_tsParseModifiers(p, &m, true, false, false);
    if (p->type != &jt__class) jsp_unexpected(p, -1);
    JsNode *node = jsp_startNodeAt(p, s, sl);
    return tsp_tsParseClassTs(p, node, false, &m);
}

static bool cb_nextIsDot(JsParser *p, void *ctx) {
    (void)ctx;
    NEXT(p);
    return p->type == &jt_dot;
}

JsNode *tsp_parseNew(JsParser *p) {
    bool meta = tsp_lookAhead(p, cb_nextIsDot, NULL);
    if (meta) return jsp_parseNew(p);
    JsNode *node = jsp_startNode(p);
    NEXT(p);
    // tsc's parsePrimaryExpression: no JSX element or `<T>x` after `new`
    if (p->type == &jt_jsxTagStart || tsp_isLt(p)) jsp_unexpected(p, -1);
    int startPos = p->start;
    JsPos sLoc = p->startLoc;
    JsNode *callee = JSP_V(p, parseSubscripts)(p, JSP_V(p, parseExprAtom)(p, NULL, JSP_FORINIT_NO, true), startPos,
                                               sLoc, true, JSP_FORINIT_NO);
    if (callee->type == JSN_TSInstantiationExpression) {
        jn_typeArguments(node) = jn_typeArguments(callee);
        callee = jn_expression(callee);
    }
    jn_callee(node) = callee;
    if (jsp_eat(p, &jt_parenL)) {
        jn_arguments(node) = parseCallArgs(p);
    } else {
        JsNodeList empty = {NULL, 0};
        jn_arguments(node) = empty;
    }
    return jsp_finishNode(p, node, JSN_NewExpression);
}

JsNode *tsp_parseParenItem(JsParser *p, JsNode *item) {
    (void)p;
    return item;
}

// ---------------------------------------------------------------- object literals / methods

static bool cb_methodNext(JsParser *p, void *ctx) {
    (void)ctx;
    NEXT(p);
    return p->type == &jt_parenL || tsp_isLt(p) || p->type == &jt_colon || p->type == &jt_comma ||
           p->type == &jt_braceR || p->type == &jt_eq;
}

void tsp_parsePropertyValue(JsParser *p, JsNode *prop, bool isPattern, bool isGenerator, bool isAsync, int startPos,
                            JsPos sLoc, JspDestructuringErrors *r, bool hadEsc) {
    if (!isPattern) {
        // `{ a?() {} }` / `{ a!: 1 }`: tsc parses them (the checker rejects)
        if (p->type == &jt_question) {
            bool methodNext = tsp_lookAhead(p, cb_methodNext, NULL);
            if (methodNext) {
                NEXT(p);
                jn_set_ts(prop, JS_TS_OPTIONAL, true);
            }
        } else if (p->type == &jt_prefix && jsp_value_is(p, "!")) {
            p->exprAllowed = false;
            NEXT(p);
            jn_set_ts(prop, JS_TS_DEFINITE, true);
        }
        if (tsp_isLt(p)) {
            jn_set(prop, JS_FLAG_METHOD, true);
            jn_value(prop) = JSP_V(p, parseMethod)(p, isGenerator, isAsync, false);
            prop->kind = SV_LIT("init");
            return;
        }
    }
    jsp_parsePropertyValue(p, prop, isPattern, isGenerator, isAsync, startPos, sLoc, r, hadEsc);
}

JsNode *tsp_parseMethod(JsParser *p, bool isGenerator, bool isAsync, bool allowDirectSuper) {
    JsNode *node = jsp_startNode(p);
    int oldYieldPos = p->yieldPos, oldAwaitPos = p->awaitPos, oldAwaitIdentPos = p->awaitIdentPos;
    jsp_initFunction(p, node);
    jn_set(node, JS_FLAG_GENERATOR, isGenerator);
    jn_set(node, JS_FLAG_ASYNC, isAsync);
    p->yieldPos = 0;
    p->awaitPos = 0;
    p->awaitIdentPos = 0;
    jsp_enterScope(p, SCOPE_FUNCTION | (isAsync ? SCOPE_ASYNC : 0) | (isGenerator ? SCOPE_GENERATOR : 0) |
                          SCOPE_SUPER | (allowDirectSuper ? SCOPE_DIRECT_SUPER : 0));
    jn_typeParameters(node) = tsp_tsTryParseTypeParameters(p);
    JsNodeVec params = tsp_tsParseParams(p);
    jn_params(node) = jsp_list(p, &params);
    jn_returnType(node) = tsp_tsParseReturnType(p, false, false);
    JsNodeType t = JSN_FunctionExpression;
    if (p->type == &jt_braceL) {
        tsp_tsBlockContext(p);
        JSP_V(p, parseFunctionBody)(p, node, false, true, JSP_FORINIT_NO);
    } else {
        // parseFunctionBlockOrSemicolon: an overload or abstract member
        jsp_semicolon(p);
        jsp_exitScope(p);
        jn_body(node) = NULL;
        t = JSN_TSEmptyBodyFunctionExpression;
    }
    p->yieldPos = oldYieldPos;
    p->awaitPos = oldAwaitPos;
    p->awaitIdentPos = oldAwaitIdentPos;
    return jsp_finishNode(p, node, t);
}

// ---------------------------------------------------------------- JSX

JsNode *tsp_jsx_parseOpeningElementAt(JsParser *p, int startPos, JsPos sLoc) {
    JsNode *node = jsp_startNodeAt(p, startPos, sLoc);
    JsNodeVec attributes = JSP_NVEC_INIT;
    JsNode *nodeName = jsxp_jsx_parseElementName(p);
    if (nodeName) jn_name(node) = nodeName;
    if (nodeName && p->type == &jt_relational && jsp_value_is(p, "<")) {
        // `<C<T> ...>`: type arguments, read with the ordinary tokenizer
        array_push(&p->context, &jc_b_expr);
        JsNode *ta = jsp_startNode(p);
        NEXT(p);
        JsNodeVec params = JSP_NVEC_INIT;
        bool first = true;
        while (!tsp_isGtStart(p)) {
            if (!first) {
                jsp_expect(p, &jt_comma);
                if (tsp_isGtStart(p)) break;
            }
            first = false;
            jsp_nvec_push(p, &params, tsp_tsParseTypeInContext(p, false));
        }
        if (!(p->type == &jt_relational && jsp_value_is(p, ">"))) tsp_splitToken(p, 1, &jt_relational, ">");
        jn_params(ta) = jsp_list(p, &params);
        jsp_finishNodeAt(p, ta, JSN_TSTypeParameterInstantiation, p->end, p->endLoc);
        jn_typeArguments(node) = ta;
        if (p->context.len && array_last(&p->context) == &jc_b_expr) p->context.len--;
        p->exprAllowed = false;  // `<C<T> />`: the `/` closes the tag
        NEXT(p);
    }
    while (p->type != &jt_slash && p->type != &jt_jsxTagEnd) jsp_nvec_push(p, &attributes, jsxp_jsx_parseAttribute(p));
    jn_attributes(node) = jsp_list(p, &attributes);
    jn_set(node, JS_FLAG_SELF_CLOSING, jsp_eat(p, &jt_slash));
    jsp_expect(p, &jt_jsxTagEnd);
    return jsp_finishNode(p, node, nodeName ? JSN_JSXOpeningElement : JSN_JSXOpeningFragment);
}

// tsc: `attr={}` is the checker's error, not the parser's.
JsNode *tsp_jsx_parseAttributeValue(JsParser *p) {
    if (p->type == &jt_braceL) {
        if (tsp_peekIs(p, &jt_ellipsis)) {
            NEXT(p);
            jsp_unexpected(p, -1);  // `a={...b}`: no spread in an attribute value
        }
        return JSP_V(p, jsx_parseExpressionContainer)(p);
    }
    return jsxp_jsx_parseAttributeValue(p);
}

// `{...children}` is a JSXSpreadChild (attributes read their own `{...}`).
JsNode *tsp_jsx_parseExpressionContainer(JsParser *p) {
    JsNode *node = jsp_startNode(p);
    NEXT(p);
    if (p->type == &jt_ellipsis) {
        NEXT(p);
        jn_expression(node) = JSP_V(p, parseExpression)(p, JSP_FORINIT_NO, NULL);
        jsp_expect(p, &jt_braceR);
        return jsp_finishNode(p, node, JSN_JSXSpreadChild);
    }
    jn_expression(node) = p->type == &jt_braceR ? jsxp_jsx_parseEmptyExpression(p)
                                                 : JSP_V(p, parseExpression)(p, JSP_FORINIT_NO, NULL);
    jsp_expect(p, &jt_braceR);
    return jsp_finishNode(p, node, JSN_JSXExpressionContainer);
}
