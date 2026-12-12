// Port of acorn 8.15.0 (MIT): expression parsing (expression.js). See
// js_parse_parser.h.

#include <stdlib.h>
#include <string.h>

#include "js_parse_parser.h"

// Operator strings live in static storage so JsNode.op can point at them.
static StrView InternOp(StrView op) {
    static const char *const kOps[] = {
        "=",   "+=",  "-=",  "*=",   "/=",  "%=",  "**=", "<<=", ">>=", ">>>=", "|=", "^=", "&=", "||=", "&&=",
        "?\?=", "||",  "&&",  "??",   "|",   "^",   "&",   "==",  "!=",  "===",  "!==", "<", ">", "<=",  ">=",
        "<<",  ">>",  ">>>", "+",    "-",   "*",   "/",   "%",   "**",  "in",   "instanceof", "!", "~", "typeof",
        "void", "delete", "++", "--"};
    for (size_t i = 0; i < sizeof kOps / sizeof kOps[0]; i++)
        if (sv_eq_cstr(op, kOps[i])) return sv_from_cstr(kOps[i]);
    return sv_make(NULL, 0);
}

static StrView value_view(const JsParser *p) { return str_view(&p->value); }

static bool IsLocalVariableAccess(JsNode *node) {
    return node->type == JSN_Identifier ||
           (node->type == JSN_ParenthesizedExpression && IsLocalVariableAccess(jn_expression(node)));
}

static bool IsPrivateFieldAccess(JsNode *node) {
    return (node->type == JSN_MemberExpression && jn_property(node)->type == JSN_PrivateIdentifier) ||
           (node->type == JSN_ChainExpression && IsPrivateFieldAccess(jn_expression(node))) ||
           (node->type == JSN_ParenthesizedExpression && IsPrivateFieldAccess(jn_expression(node)));
}

// A copy of `s` with \r\n and \r turned into \n, in the result arena.
static StrView NormalizeTemplateRaw(JsParser *p, StrView s) {
    Str o = STR_INIT;
    str_reserve(&o, s.len);
    for (size_t i = 0; i < s.len; ++i) {
        if (s.ptr[i] == '\r') {
            str_push(&o, '\n');
            if (i + 1 < s.len && s.ptr[i + 1] == '\n') ++i;
        } else {
            str_push(&o, s.ptr[i]);
        }
    }
    StrView r = jsp_str(p, str_view(&o));
    str_free(&o);
    return r;
}

// ---------------------------------------------------------------- property clash

static JspPropHashEntry *prop_hash_push(JsParser *p, JspPropHash *h, StrView name) {
    if (h->len == h->cap) {
        size_t cap = h->cap ? h->cap * 2 : 8;
        JspPropHashEntry *items = (JspPropHashEntry *)arena_alloc(&p->tmp, xmul(cap, sizeof *items));
        if (h->len) memcpy(items, h->entries, h->len * sizeof *items);
        h->entries = items;
        h->cap = cap;
    }
    JspPropHashEntry *e = &h->entries[h->len++];
    e->name = name;
    e->init = e->get = e->set = false;
    return e;
}

void jsp_checkPropClash(JsParser *p, JsNode *prop, JspPropHash *propHash, JspDestructuringErrors *r) {
    if (p->ecmaVersion >= 9 && prop->type == JSN_SpreadElement) return;
    if (p->ecmaVersion >= 6 &&
        (jn_has(prop, JS_FLAG_COMPUTED) || jn_has(prop, JS_FLAG_METHOD) || jn_has(prop, JS_FLAG_SHORTHAND)))
        return;
    JsNode *key = jn_key(prop);
    StrView name;
    if (key->type == JSN_Identifier) {
        name = key->str;
    } else if (key->type == JSN_Literal) {
        switch (key->lit) {
        case JS_LIT_STRING:
            name = key->str2;
            break;
        case JS_LIT_NUMBER: {
            Str s = STR_INIT;
            js_number_to_string(&s, key->num);
            name = jsp_tmp_str(p, str_view(&s));
            str_free(&s);
            break;
        }
        case JS_LIT_BIGINT:
            name = key->str2;
            break;
        case JS_LIT_NULL:
            name = SV_LIT("null");
            break;
        case JS_LIT_BOOL:
            name = jn_has(key, JS_FLAG_BOOL_VALUE) ? SV_LIT("true") : SV_LIT("false");
            break;
        default:
            name = jsp_cat(p, 4, SV_LIT("/"), key->str2, SV_LIT("/"), key->str3);
            break;
        }
    } else {
        return;
    }
    StrView kind = prop->kind;
    if (p->ecmaVersion >= 6) {
        if (sv_eq_cstr(name, "__proto__") && sv_eq_cstr(kind, "init")) {
            if (propHash->proto) {
                if (r) {
                    if (r->doubleProto < 0) r->doubleProto = (int)key->ustart;
                } else {
                    JSP_V(p, raiseRecoverable)(p, (int)key->ustart, SV_LIT("Redefinition of __proto__ property"));
                }
            }
            propHash->proto = true;
        }
        return;
    }
    JspPropHashEntry *other = NULL;
    for (size_t i = 0; i < propHash->len; i++)
        if (sv_eq(propHash->entries[i].name, name)) other = &propHash->entries[i];
    if (other) {
        bool redefinition;
        if (sv_eq_cstr(kind, "init"))
            redefinition = (p->strict && other->init) || other->get || other->set;
        else
            redefinition = other->init || (sv_eq_cstr(kind, "get") ? other->get : other->set);
        if (redefinition) JSP_V(p, raiseRecoverable)(p, (int)key->ustart, SV_LIT("Redefinition of property"));
    } else {
        other = prop_hash_push(p, propHash, jsp_tmp_str(p, name));
    }
    if (sv_eq_cstr(kind, "init")) other->init = true;
    if (sv_eq_cstr(kind, "get")) other->get = true;
    if (sv_eq_cstr(kind, "set")) other->set = true;
}

// ---------------------------------------------------------------- expressions

JsNode *jsp_parseExpression(JsParser *p, JspForInit forInit, JspDestructuringErrors *r) {
    int startPos = p->start;
    JsPos sLoc = p->startLoc;
    JsNode *expr = JSP_V(p, parseMaybeAssign)(p, forInit, r, false);
    if (p->type == &jt_comma) {
        JsNode *node = jsp_startNodeAt(p, startPos, sLoc);
        JsNodeVec exprs = JSP_NVEC_INIT;
        jsp_nvec_push(p, &exprs, expr);
        while (jsp_eat(p, &jt_comma)) {
            JsNode *e = JSP_V(p, parseMaybeAssign)(p, forInit, r, false);
            jsp_nvec_push(p, &exprs, e);
        }
        jn_expressions(node) = jsp_list(p, &exprs);
        return jsp_finishNode(p, node, JSN_SequenceExpression);
    }
    return expr;
}

static JsNode *parseMaybeAssign_body(JsParser *p, JspForInit forInit, JspDestructuringErrors *r,
                                     bool afterLeftParseParenItem) {
    if (jsp_isContextual(p, "yield")) {
        if (jsp_inGenerator(p)) return JSP_V(p, parseYield)(p, forInit);
        p->exprAllowed = false;
    }
    bool ownDestructuringErrors = false;
    int oldParenAssign = -1, oldTrailingComma = -1, oldDoubleProto = -1;
    JspDestructuringErrors own = JSP_DESTRUCTURING_INIT;
    if (r) {
        oldParenAssign = r->parenthesizedAssign;
        oldTrailingComma = r->trailingComma;
        oldDoubleProto = r->doubleProto;
        r->parenthesizedAssign = r->trailingComma = -1;
    } else {
        r = &own;
        ownDestructuringErrors = true;
    }
    int startPos = p->start;
    JsPos sLoc = p->startLoc;
    if (p->type == &jt_parenL || p->type == &jt_name) {
        p->potentialArrowAt = p->start;
        p->potentialArrowInForAwait = forInit == JSP_FORINIT_AWAIT;
    }
    JsNode *left = JSP_V(p, parseMaybeConditional)(p, forInit, r);
    if (afterLeftParseParenItem) left = JSP_V(p, parseParenItem)(p, left);
    if (p->type->isAssign) {
        JsNode *node = jsp_startNodeAt(p, startPos, sLoc);
        node->op = InternOp(value_view(p));
        if (p->type == &jt_eq) left = JSP_V(p, toAssignable)(p, left, false, r);
        if (!ownDestructuringErrors) r->parenthesizedAssign = r->trailingComma = r->doubleProto = -1;
        if (r->shorthandAssign >= (int)left->ustart) r->shorthandAssign = -1;
        if (p->type == &jt_eq)
            JSP_V(p, checkLValPattern)(p, left, BIND_NONE, NULL);
        else
            JSP_V(p, checkLValSimple)(p, left, BIND_NONE, NULL);
        jn_left(node) = left;
        JSP_V(p, next)(p, false);
        jn_right(node) = JSP_V(p, parseMaybeAssign)(p, forInit, NULL, false);
        if (oldDoubleProto > -1) r->doubleProto = oldDoubleProto;
        return jsp_finishNode(p, node, JSN_AssignmentExpression);
    }
    if (ownDestructuringErrors) JSP_V(p, checkExpressionErrors)(p, r, true);
    if (oldParenAssign > -1) r->parenthesizedAssign = oldParenAssign;
    if (oldTrailingComma > -1) r->trailingComma = oldTrailingComma;
    return left;
}

JsNode *jsp_parseMaybeAssign(JsParser *p, JspForInit forInit, JspDestructuringErrors *r, bool afterLeftParseParenItem) {
    JspDepthGuard guard;
    jsp_depth_enter(p, &guard);
    JsNode *n = parseMaybeAssign_body(p, forInit, r, afterLeftParseParenItem);
    jsp_depth_leave(p, &guard);
    return n;
}

JsNode *jsp_parseMaybeConditional(JsParser *p, JspForInit forInit, JspDestructuringErrors *r) {
    int startPos = p->start;
    JsPos sLoc = p->startLoc;
    JsNode *expr = JSP_V(p, parseExprOps)(p, forInit, r);
    if (JSP_V(p, checkExpressionErrors)(p, r, false)) return expr;
    if (jsp_eat(p, &jt_question)) {
        JsNode *node = jsp_startNodeAt(p, startPos, sLoc);
        jn_test(node) = expr;
        jn_consequent(node) = JSP_V(p, parseMaybeAssign)(p, JSP_FORINIT_NO, NULL, false);
        jsp_expect(p, &jt_colon);
        jn_alternate(node) = JSP_V(p, parseMaybeAssign)(p, forInit, NULL, false);
        return jsp_finishNode(p, node, JSN_ConditionalExpression);
    }
    return expr;
}

JsNode *jsp_parseExprOps(JsParser *p, JspForInit forInit, JspDestructuringErrors *r) {
    int startPos = p->start;
    JsPos sLoc = p->startLoc;
    JsNode *expr = JSP_V(p, parseMaybeUnary)(p, r, false, false, forInit);
    if (JSP_V(p, checkExpressionErrors)(p, r, false)) return expr;
    return (int)expr->ustart == startPos && expr->type == JSN_ArrowFunctionExpression
               ? expr
               : JSP_V(p, parseExprOp)(p, expr, startPos, sLoc, -1, forInit);
}

JsNode *jsp_parseExprOp(JsParser *p, JsNode *left, int leftStartPos, JsPos leftStartLoc, int minPrec,
                        JspForInit forInit) {
    // acorn's tail call `return this.parseExprOp(node, ...)` is the loop.
    for (;;) {
        int prec = p->type->binop;
        if (prec < 0 || (forInit != JSP_FORINIT_NO && p->type == &jt__in) || prec <= minPrec) return left;
        bool logical = p->type == &jt_logicalOR || p->type == &jt_logicalAND;
        bool coalesce = p->type == &jt_coalesce;
        if (coalesce) prec = jt_logicalAND.binop;
        // (InternOp's result is static, so interning before next() is the
        // same as interning a copy afterwards.)
        StrView op = InternOp(value_view(p));
        JSP_V(p, next)(p, false);
        int startPos = p->start;
        JsPos sLoc = p->startLoc;
        JsNode *unary = JSP_V(p, parseMaybeUnary)(p, NULL, false, false, forInit);
        JsNode *right = JSP_V(p, parseExprOp)(p, unary, startPos, sLoc, prec, forInit);
        JsNode *node = jsp_buildBinary(p, leftStartPos, leftStartLoc, left, right, op, logical || coalesce);
        if ((logical && p->type == &jt_coalesce) ||
            (coalesce && (p->type == &jt_logicalOR || p->type == &jt_logicalAND)))
            JSP_V(p, raiseRecoverable)(
                p, p->start,
                SV_LIT("Logical expressions and coalesce expressions cannot be mixed. Wrap either by parentheses"));
        left = node;
    }
}

JsNode *jsp_buildBinary(JsParser *p, int startPos, JsPos sLoc, JsNode *left, JsNode *right, StrView op,
                        bool logical) {
    if (right->type == JSN_PrivateIdentifier)
        jsp_raise(p, (int)right->ustart, SV_LIT("Private identifier can only be left side of binary expression"));
    JsNode *node = jsp_startNodeAt(p, startPos, sLoc);
    jn_left(node) = left;
    node->op = op;
    jn_right(node) = right;
    return jsp_finishNode(p, node, logical ? JSN_LogicalExpression : JSN_BinaryExpression);
}

static JsNode *parseMaybeUnary_body(JsParser *p, JspDestructuringErrors *r, bool sawUnary, bool incDec,
                                    JspForInit forInit) {
    int startPos = p->start;
    JsPos sLoc = p->startLoc;
    JsNode *expr;
    if (jsp_isContextual(p, "await") && jsp_canAwait(p)) {
        expr = JSP_V(p, parseAwait)(p, forInit);
        sawUnary = true;
    } else if (p->type->prefix) {
        JsNode *node = jsp_startNode(p);
        bool update = p->type == &jt_incDec;
        node->op = InternOp(value_view(p));
        jn_set(node, JS_FLAG_PREFIX, true);
        JSP_V(p, next)(p, false);
        jn_argument(node) = JSP_V(p, parseMaybeUnary)(p, NULL, true, update, forInit);
        JSP_V(p, checkExpressionErrors)(p, r, true);
        if (update)
            JSP_V(p, checkLValSimple)(p, jn_argument(node), BIND_NONE, NULL);
        else if (p->strict && sv_eq_cstr(node->op, "delete") && IsLocalVariableAccess(jn_argument(node)))
            JSP_V(p, raiseRecoverable)(p, (int)node->ustart, SV_LIT("Deleting local variable in strict mode"));
        else if (sv_eq_cstr(node->op, "delete") && IsPrivateFieldAccess(jn_argument(node)))
            JSP_V(p, raiseRecoverable)(p, (int)node->ustart, SV_LIT("Private fields can not be deleted"));
        else
            sawUnary = true;
        expr = jsp_finishNode(p, node, update ? JSN_UpdateExpression : JSN_UnaryExpression);
    } else if (!sawUnary && p->type == &jt_privateId) {
        if ((forInit != JSP_FORINIT_NO || p->privateNameStack.len == 0) && p->checkPrivateFields)
            jsp_unexpected(p, -1);
        expr = JSP_V(p, parsePrivateIdent)(p);
        if (p->type != &jt__in) jsp_unexpected(p, -1);
    } else {
        expr = JSP_V(p, parseExprSubscripts)(p, r, forInit);
        if (JSP_V(p, checkExpressionErrors)(p, r, false)) return expr;
        while (p->type->postfix && !jsp_canInsertSemicolon(p)) {
            JsNode *node = jsp_startNodeAt(p, startPos, sLoc);
            node->op = InternOp(value_view(p));
            jn_set(node, JS_FLAG_PREFIX, false);
            jn_argument(node) = expr;
            JSP_V(p, checkLValSimple)(p, expr, BIND_NONE, NULL);
            JSP_V(p, next)(p, false);
            expr = jsp_finishNode(p, node, JSN_UpdateExpression);
        }
    }
    if (!incDec && jsp_eat(p, &jt_starstar)) {
        if (sawUnary) jsp_unexpected(p, p->lastTokStart);
        return jsp_buildBinary(p, startPos, sLoc, expr, JSP_V(p, parseMaybeUnary)(p, NULL, false, false, forInit),
                               SV_LIT("**"), false);
    }
    return expr;
}

JsNode *jsp_parseMaybeUnary(JsParser *p, JspDestructuringErrors *r, bool sawUnary, bool incDec, JspForInit forInit) {
    JspDepthGuard guard;
    jsp_depth_enter(p, &guard);
    JsNode *n = parseMaybeUnary_body(p, r, sawUnary, incDec, forInit);
    jsp_depth_leave(p, &guard);
    return n;
}

JsNode *jsp_parseExprSubscripts(JsParser *p, JspDestructuringErrors *r, JspForInit forInit) {
    int startPos = p->start;
    JsPos sLoc = p->startLoc;
    JsNode *expr = JSP_V(p, parseExprAtom)(p, r, forInit, false);
    if (expr->type == JSN_ArrowFunctionExpression && !jsp_u16_eq_ascii(jsp_slice(p, p->lastTokStart, p->lastTokEnd), ")"))
        return expr;
    JsNode *result = JSP_V(p, parseSubscripts)(p, expr, startPos, sLoc, false, forInit);
    if (r && result->type == JSN_MemberExpression) {
        int rs = (int)result->ustart;
        if (r->parenthesizedAssign >= rs) r->parenthesizedAssign = -1;
        if (r->parenthesizedBind >= rs) r->parenthesizedBind = -1;
        if (r->trailingComma >= rs) r->trailingComma = -1;
    }
    return result;
}

JsNode *jsp_parseSubscripts(JsParser *p, JsNode *base, int startPos, JsPos sLoc, bool noCalls, JspForInit forInit) {
    bool maybeAsyncArrow = p->ecmaVersion >= 8 && base->type == JSN_Identifier && sv_eq_cstr(base->str, "async") &&
                           p->lastTokEnd == (int)base->uend && !jsp_canInsertSemicolon(p) &&
                           base->uend - base->ustart == 5 && p->potentialArrowAt == (int)base->ustart;
    bool optionalChained = false;
    for (;;) {
        JsNode *element =
            JSP_V(p, parseSubscript)(p, base, startPos, sLoc, noCalls, maybeAsyncArrow, optionalChained, forInit);
        if ((element->type == JSN_MemberExpression || element->type == JSN_CallExpression) &&
            jn_has(element, JS_FLAG_OPTIONAL))
            optionalChained = true;
        if (element == base || element->type == JSN_ArrowFunctionExpression) {
            if (optionalChained) {
                JsNode *chainNode = jsp_startNodeAt(p, startPos, sLoc);
                jn_expression(chainNode) = element;
                element = jsp_finishNode(p, chainNode, JSN_ChainExpression);
            }
            return element;
        }
        base = element;
    }
}

bool jsp_shouldParseAsyncArrow(JsParser *p) { return !jsp_canInsertSemicolon(p) && jsp_eat(p, &jt_arrow); }

JsNode *jsp_parseSubscriptAsyncArrow(JsParser *p, int startPos, JsPos sLoc, JsNodeVec *exprList, JspForInit forInit) {
    return JSP_V(p, parseArrowExpression)(p, jsp_startNodeAt(p, startPos, sLoc), exprList, true, forInit);
}

JsNode *jsp_parseSubscript(JsParser *p, JsNode *base, int startPos, JsPos sLoc, bool noCalls, bool maybeAsyncArrow,
                           bool optionalChained, JspForInit forInit) {
    bool optionalSupported = p->ecmaVersion >= 11;
    bool optional = optionalSupported && jsp_eat(p, &jt_questionDot);
    if (noCalls && optional)
        jsp_raise(p, p->lastTokStart, SV_LIT("Optional chaining cannot appear in the callee of new expressions"));
    bool computed = jsp_eat(p, &jt_bracketL);
    if (computed || (optional && p->type != &jt_parenL && p->type != &jt_backQuote) || jsp_eat(p, &jt_dot)) {
        JsNode *node = jsp_startNodeAt(p, startPos, sLoc);
        jn_object(node) = base;
        if (computed) {
            jn_property(node) = JSP_V(p, parseExpression)(p, JSP_FORINIT_NO, NULL);
            jsp_expect(p, &jt_bracketR);
        } else if (p->type == &jt_privateId && base->type != JSN_Super) {
            jn_property(node) = JSP_V(p, parsePrivateIdent)(p);
        } else {
            jn_property(node) = JSP_V(p, parseIdent)(p, true);
        }
        jn_set(node, JS_FLAG_COMPUTED, computed);
        if (optionalSupported) jn_set(node, JS_FLAG_OPTIONAL, optional);
        base = jsp_finishNode(p, node, JSN_MemberExpression);
    } else if (!noCalls && jsp_eat(p, &jt_parenL)) {
        JspDestructuringErrors refDE = JSP_DESTRUCTURING_INIT;
        int oldYieldPos = p->yieldPos, oldAwaitPos = p->awaitPos, oldAwaitIdentPos = p->awaitIdentPos;
        p->yieldPos = 0;
        p->awaitPos = 0;
        p->awaitIdentPos = 0;
        JsNodeVec exprList = JSP_V(p, parseExprList)(p, &jt_parenR, p->ecmaVersion >= 8, false, &refDE);
        if (maybeAsyncArrow && !optional && JSP_V(p, shouldParseAsyncArrow)(p)) {
            JSP_V(p, checkPatternErrors)(p, &refDE, false);
            JSP_V(p, checkYieldAwaitInDefaultParams)(p);
            if (p->awaitIdentPos > 0)
                jsp_raise(p, p->awaitIdentPos, SV_LIT("Cannot use 'await' as identifier inside an async function"));
            p->yieldPos = oldYieldPos;
            p->awaitPos = oldAwaitPos;
            p->awaitIdentPos = oldAwaitIdentPos;
            return JSP_V(p, parseSubscriptAsyncArrow)(p, startPos, sLoc, &exprList, forInit);
        }
        JSP_V(p, checkExpressionErrors)(p, &refDE, true);
        p->yieldPos = oldYieldPos ? oldYieldPos : p->yieldPos;
        p->awaitPos = oldAwaitPos ? oldAwaitPos : p->awaitPos;
        p->awaitIdentPos = oldAwaitIdentPos ? oldAwaitIdentPos : p->awaitIdentPos;
        JsNode *node = jsp_startNodeAt(p, startPos, sLoc);
        jn_callee(node) = base;
        jn_arguments(node) = jsp_list(p, &exprList);
        if (optionalSupported) jn_set(node, JS_FLAG_OPTIONAL, optional);
        base = jsp_finishNode(p, node, JSN_CallExpression);
    } else if (p->type == &jt_backQuote) {
        if (optional || optionalChained)
            jsp_raise(p, p->start, SV_LIT("Optional chaining cannot appear in the tag of tagged template expressions"));
        JsNode *node = jsp_startNodeAt(p, startPos, sLoc);
        jn_tag(node) = base;
        jn_quasi(node) = JSP_V(p, parseTemplate)(p, true);
        base = jsp_finishNode(p, node, JSN_TaggedTemplateExpression);
    }
    return base;
}

JsNode *jsp_parseExprAtom(JsParser *p, JspDestructuringErrors *r, JspForInit forInit, bool forNew) {
    return jsp_parseExprAtomBase(p, r, forInit, forNew);
}

static JsNode *parseExprAtomBase_body(JsParser *p, JspDestructuringErrors *r, JspForInit forInit, bool forNew) {
    if (p->type == &jt_slash) jsp_readRegexp(p);
    JsNode *node;
    bool canBeArrow = p->potentialArrowAt == p->start;
    if (p->type == &jt__super) {
        if (!jsp_allowSuper(p)) jsp_raise(p, p->start, SV_LIT("'super' keyword outside a method"));
        node = jsp_startNode(p);
        JSP_V(p, next)(p, false);
        if (p->type == &jt_parenL && !jsp_allowDirectSuper(p))
            jsp_raise(p, (int)node->ustart, SV_LIT("super() call outside constructor of a subclass"));
        if (p->type != &jt_dot && p->type != &jt_bracketL && p->type != &jt_parenL) jsp_unexpected(p, -1);
        return jsp_finishNode(p, node, JSN_Super);
    }
    if (p->type == &jt__this) {
        node = jsp_startNode(p);
        JSP_V(p, next)(p, false);
        return jsp_finishNode(p, node, JSN_ThisExpression);
    }
    if (p->type == &jt_name) {
        int startPos = p->start;
        JsPos sLoc = p->startLoc;
        bool hadEsc = p->containsEsc;
        JsNode *id = JSP_V(p, parseIdent)(p, false);
        if (p->ecmaVersion >= 8 && !hadEsc && sv_eq_cstr(id->str, "async") && !jsp_canInsertSemicolon(p) &&
            jsp_eat(p, &jt__function)) {
            jsp_overrideContext(p, &jc_f_expr);
            return JSP_V(p, parseFunction)(p, jsp_startNodeAt(p, startPos, sLoc), 0, false, true, forInit);
        }
        if (canBeArrow && !jsp_canInsertSemicolon(p)) {
            if (jsp_eat(p, &jt_arrow)) {
                JsNodeVec params = JSP_NVEC_INIT;
                jsp_nvec_push(p, &params, id);
                return JSP_V(p, parseArrowExpression)(p, jsp_startNodeAt(p, startPos, sLoc), &params, false, forInit);
            }
            if (p->ecmaVersion >= 8 && sv_eq_cstr(id->str, "async") && p->type == &jt_name && !hadEsc &&
                (!p->potentialArrowInForAwait || !jsp_value_is(p, "of") || p->containsEsc)) {
                id = JSP_V(p, parseIdent)(p, false);
                if (jsp_canInsertSemicolon(p) || !jsp_eat(p, &jt_arrow)) jsp_unexpected(p, -1);
                JsNodeVec params = JSP_NVEC_INIT;
                jsp_nvec_push(p, &params, id);
                return JSP_V(p, parseArrowExpression)(p, jsp_startNodeAt(p, startPos, sLoc), &params, true, forInit);
            }
        }
        return id;
    }
    if (p->type == &jt_regexp || p->type == &jt_num || p->type == &jt_string) return JSP_V(p, parseLiteral)(p);
    if (p->type == &jt__null || p->type == &jt__true || p->type == &jt__false) {
        node = jsp_startNode(p);
        node->lit = p->type == &jt__null ? JS_LIT_NULL : JS_LIT_BOOL;
        jn_set(node, JS_FLAG_BOOL_VALUE, p->type == &jt__true);
        node->str = sv_from_cstr(p->type->keyword);
        JSP_V(p, next)(p, false);
        return jsp_finishNode(p, node, JSN_Literal);
    }
    if (p->type == &jt_parenL) {
        int s = p->start;
        JsNode *expr = JSP_V(p, parseParenAndDistinguishExpression)(p, canBeArrow, forInit);
        if (r) {
            if (r->parenthesizedAssign < 0 && !jsp_isSimpleAssignTarget(p, expr)) r->parenthesizedAssign = s;
            if (r->parenthesizedBind < 0) r->parenthesizedBind = s;
        }
        return expr;
    }
    if (p->type == &jt_bracketL) {
        node = jsp_startNode(p);
        JSP_V(p, next)(p, false);
        JsNodeVec elts = JSP_V(p, parseExprList)(p, &jt_bracketR, true, true, r);
        jn_elements(node) = jsp_list(p, &elts);
        return jsp_finishNode(p, node, JSN_ArrayExpression);
    }
    if (p->type == &jt_braceL) {
        jsp_overrideContext(p, &jc_b_expr);
        return JSP_V(p, parseObj)(p, false, r);
    }
    if (p->type == &jt__function) {
        node = jsp_startNode(p);
        JSP_V(p, next)(p, false);
        return JSP_V(p, parseFunction)(p, node, 0, false, false, JSP_FORINIT_NO);
    }
    if (p->type == &jt__class) return JSP_V(p, parseClass)(p, jsp_startNode(p), 0);
    if (p->type == &jt__new) return JSP_V(p, parseNew)(p);
    if (p->type == &jt_backQuote) return JSP_V(p, parseTemplate)(p, false);
    if (p->type == &jt__import) {
        if (p->ecmaVersion >= 11) return JSP_V(p, parseExprImport)(p, forNew);
        jsp_unexpected(p, -1);
    }
    return JSP_V(p, parseExprAtomDefault)(p);
}

JsNode *jsp_parseExprAtomBase(JsParser *p, JspDestructuringErrors *r, JspForInit forInit, bool forNew) {
    JspDepthGuard guard;
    jsp_depth_enter(p, &guard);
    JsNode *n = parseExprAtomBase_body(p, r, forInit, forNew);
    jsp_depth_leave(p, &guard);
    return n;
}

JsNode *jsp_parseExprAtomDefault(JsParser *p) { jsp_unexpected(p, -1); }

JsNode *jsp_parseExprImport(JsParser *p, bool forNew) {
    JsNode *node = jsp_startNode(p);
    if (p->containsEsc) JSP_V(p, raiseRecoverable)(p, p->start, SV_LIT("Escape sequence in keyword import"));
    JSP_V(p, next)(p, false);
    if (p->type == &jt_parenL && !forNew) return JSP_V(p, parseDynamicImport)(p, node);
    if (p->type == &jt_dot) {
        JsNode *meta = jsp_startNodeAt(p, (int)node->ustart, node->loc_start);
        meta->str = SV_LIT("import");
        jn_meta(node) = jsp_finishNode(p, meta, JSN_Identifier);
        return JSP_V(p, parseImportMeta)(p, node);
    }
    jsp_unexpected(p, -1);
}

JsNode *jsp_parseDynamicImport(JsParser *p, JsNode *node) {
    JSP_V(p, next)(p, false);
    jn_source(node) = JSP_V(p, parseMaybeAssign)(p, JSP_FORINIT_NO, NULL, false);
    if (p->ecmaVersion >= 16) {
        jn_set(node, JS_FLAG_HAS_OPTIONS, true);
        if (!jsp_eat(p, &jt_parenR)) {
            jsp_expect(p, &jt_comma);
            if (!jsp_afterTrailingComma(p, &jt_parenR, false)) {
                jn_options(node) = JSP_V(p, parseMaybeAssign)(p, JSP_FORINIT_NO, NULL, false);
                if (!jsp_eat(p, &jt_parenR)) {
                    jsp_expect(p, &jt_comma);
                    if (!jsp_afterTrailingComma(p, &jt_parenR, false)) jsp_unexpected(p, -1);
                }
            } else {
                jn_options(node) = NULL;
            }
        } else {
            jn_options(node) = NULL;
        }
    } else {
        if (!jsp_eat(p, &jt_parenR)) {
            int errorPos = p->start;
            if (jsp_eat(p, &jt_comma) && jsp_eat(p, &jt_parenR))
                JSP_V(p, raiseRecoverable)(p, errorPos, SV_LIT("Trailing comma is not allowed in import()"));
            else
                jsp_unexpected(p, errorPos);
        }
    }
    return jsp_finishNode(p, node, JSN_ImportExpression);
}

JsNode *jsp_parseImportMeta(JsParser *p, JsNode *node) {
    JSP_V(p, next)(p, false);
    bool hadEsc = p->containsEsc;
    jn_property(node) = JSP_V(p, parseIdent)(p, true);
    if (!sv_eq_cstr(jn_property(node)->str, "meta"))
        JSP_V(p, raiseRecoverable)(p, (int)jn_property(node)->ustart,
                                   SV_LIT("The only valid meta property for import is 'import.meta'"));
    if (hadEsc)
        JSP_V(p, raiseRecoverable)(p, (int)node->ustart, SV_LIT("'import.meta' must not contain escaped characters"));
    if (p->sourceType != JS_SOURCE_MODULE && !p->allowImportExportEverywhere)
        JSP_V(p, raiseRecoverable)(p, (int)node->ustart, SV_LIT("Cannot use 'import.meta' outside a module"));
    return jsp_finishNode(p, node, JSN_MetaProperty);
}

JsNode *jsp_parseLiteral(JsParser *p) {
    JsNode *node = jsp_startNode(p);
    if (p->type == &jt_num) {
        node->lit = p->numIsBigInt ? JS_LIT_BIGINT : JS_LIT_NUMBER;
        node->num = p->numValue;
        if (p->numIsBigInt) node->str2 = jsp_str(p, str_view(&p->bigintValue));
    } else if (p->type == &jt_regexp) {
        node->lit = JS_LIT_REGEXP;
        node->str2 = jsp_str(p, str_view(&p->regexPattern));
        node->str3 = jsp_str(p, str_view(&p->regexFlags));
    } else {
        node->lit = JS_LIT_STRING;
        node->str2 = jsp_str(p, value_view(p));
    }
    node->str = jsp_str(p, jsp_sliceStr(p, p->start, p->end));
    JSP_V(p, next)(p, false);
    return jsp_finishNode(p, node, JSN_Literal);
}

JsNode *jsp_parseParenExpression(JsParser *p) {
    jsp_expect(p, &jt_parenL);
    JsNode *val = JSP_V(p, parseExpression)(p, JSP_FORINIT_NO, NULL);
    jsp_expect(p, &jt_parenR);
    return val;
}

bool jsp_shouldParseArrow(JsParser *p, JsNodeVec *exprList) {
    (void)exprList;
    return !jsp_canInsertSemicolon(p);
}

JsNode *jsp_parseParenAndDistinguishExpression(JsParser *p, bool canBeArrow, JspForInit forInit) {
    int startPos = p->start;
    JsPos sLoc = p->startLoc;
    JsNode *val;
    bool allowTrailingComma = p->ecmaVersion >= 8;
    if (p->ecmaVersion >= 6) {
        JSP_V(p, next)(p, false);
        int innerStartPos = p->start;
        JsPos innerStartLoc = p->startLoc;
        JsNodeVec exprList = JSP_NVEC_INIT;
        bool first = true, lastIsComma = false;
        JspDestructuringErrors refDE = JSP_DESTRUCTURING_INIT;
        int oldYieldPos = p->yieldPos, oldAwaitPos = p->awaitPos, spreadStart = 0;
        p->yieldPos = 0;
        p->awaitPos = 0;
        while (p->type != &jt_parenR) {
            if (first)
                first = false;
            else
                jsp_expect(p, &jt_comma);
            if (allowTrailingComma && jsp_afterTrailingComma(p, &jt_parenR, true)) {
                lastIsComma = true;
                break;
            } else if (p->type == &jt_ellipsis) {
                spreadStart = p->start;
                JsNode *rest = JSP_V(p, parseRestBinding)(p);
                jsp_nvec_push(p, &exprList, JSP_V(p, parseParenItem)(p, rest));
                if (p->type == &jt_comma)
                    JSP_V(p, raiseRecoverable)(p, p->start, SV_LIT("Comma is not permitted after the rest element"));
                break;
            } else {
                JsNode *e = JSP_V(p, parseMaybeAssign)(p, JSP_FORINIT_NO, &refDE, true);
                jsp_nvec_push(p, &exprList, e);
            }
        }
        int innerEndPos = p->lastTokEnd;
        JsPos innerEndLoc = p->lastTokEndLoc;
        jsp_expect(p, &jt_parenR);
        if (canBeArrow && JSP_V(p, shouldParseArrow)(p, &exprList) && jsp_eat(p, &jt_arrow)) {
            JSP_V(p, checkPatternErrors)(p, &refDE, false);
            JSP_V(p, checkYieldAwaitInDefaultParams)(p);
            p->yieldPos = oldYieldPos;
            p->awaitPos = oldAwaitPos;
            return JSP_V(p, parseParenArrowList)(p, startPos, sLoc, &exprList, forInit);
        }
        if (exprList.len == 0 || lastIsComma) jsp_unexpected(p, p->lastTokStart);
        if (spreadStart) jsp_unexpected(p, spreadStart);
        JSP_V(p, checkExpressionErrors)(p, &refDE, true);
        p->yieldPos = oldYieldPos ? oldYieldPos : p->yieldPos;
        p->awaitPos = oldAwaitPos ? oldAwaitPos : p->awaitPos;
        if (exprList.len > 1) {
            val = jsp_startNodeAt(p, innerStartPos, innerStartLoc);
            jn_expressions(val) = jsp_list(p, &exprList);
            jsp_finishNodeAt(p, val, JSN_SequenceExpression, innerEndPos, innerEndLoc);
        } else {
            val = exprList.items[0];
        }
    } else {
        val = JSP_V(p, parseParenExpression)(p);
    }
    if (p->preserveParens) {
        JsNode *par = jsp_startNodeAt(p, startPos, sLoc);
        jn_expression(par) = val;
        return jsp_finishNode(p, par, JSN_ParenthesizedExpression);
    }
    return val;
}

JsNode *jsp_parseParenItem(JsParser *p, JsNode *item) {
    (void)p;
    return item;
}

JsNode *jsp_parseParenArrowList(JsParser *p, int startPos, JsPos sLoc, JsNodeVec *exprList, JspForInit forInit) {
    return JSP_V(p, parseArrowExpression)(p, jsp_startNodeAt(p, startPos, sLoc), exprList, false, forInit);
}

JsNode *jsp_parseNew(JsParser *p) {
    if (p->containsEsc) JSP_V(p, raiseRecoverable)(p, p->start, SV_LIT("Escape sequence in keyword new"));
    JsNode *node = jsp_startNode(p);
    JSP_V(p, next)(p, false);
    if (p->ecmaVersion >= 6 && p->type == &jt_dot) {
        JsNode *meta = jsp_startNodeAt(p, (int)node->ustart, node->loc_start);
        meta->str = SV_LIT("new");
        jn_meta(node) = jsp_finishNode(p, meta, JSN_Identifier);
        JSP_V(p, next)(p, false);
        bool hadEsc = p->containsEsc;
        jn_property(node) = JSP_V(p, parseIdent)(p, true);
        if (!sv_eq_cstr(jn_property(node)->str, "target"))
            JSP_V(p, raiseRecoverable)(p, (int)jn_property(node)->ustart,
                                       SV_LIT("The only valid meta property for new is 'new.target'"));
        if (hadEsc)
            JSP_V(p, raiseRecoverable)(p, (int)node->ustart, SV_LIT("'new.target' must not contain escaped characters"));
        if (!jsp_allowNewDotTarget(p))
            JSP_V(p, raiseRecoverable)(p, (int)node->ustart,
                                       SV_LIT("'new.target' can only be used in functions and class static block"));
        return jsp_finishNode(p, node, JSN_MetaProperty);
    }
    int startPos = p->start;
    JsPos sLoc = p->startLoc;
    JsNode *atom = JSP_V(p, parseExprAtom)(p, NULL, JSP_FORINIT_NO, true);
    jn_callee(node) = JSP_V(p, parseSubscripts)(p, atom, startPos, sLoc, true, JSP_FORINIT_NO);
    if (jsp_eat(p, &jt_parenL)) {
        JsNodeVec args = JSP_V(p, parseExprList)(p, &jt_parenR, p->ecmaVersion >= 8, false, NULL);
        jn_arguments(node) = jsp_list(p, &args);
    } else {
        JsNodeList empty = {NULL, 0};
        jn_arguments(node) = empty;
    }
    return jsp_finishNode(p, node, JSN_NewExpression);
}

JsNode *jsp_parseTemplateElement(JsParser *p, bool isTagged) {
    JsNode *elem = jsp_startNode(p);
    if (p->type == &jt_invalidTemplate) {
        if (!isTagged)
            JSP_V(p, raiseRecoverable)(p, p->start, SV_LIT("Bad escape sequence in untagged template literal"));
        elem->str = NormalizeTemplateRaw(p, value_view(p));
        jn_set(elem, JS_FLAG_HAS_COOKED, false);
    } else {
        elem->str = NormalizeTemplateRaw(p, jsp_sliceStr(p, p->start, p->end));
        elem->str2 = jsp_str(p, value_view(p));
        jn_set(elem, JS_FLAG_HAS_COOKED, true);
    }
    JSP_V(p, next)(p, false);
    jn_set(elem, JS_FLAG_TAIL, p->type == &jt_backQuote);
    return jsp_finishNode(p, elem, JSN_TemplateElement);
}

JsNode *jsp_parseTemplate(JsParser *p, bool isTagged) {
    JsNode *node = jsp_startNode(p);
    JSP_V(p, next)(p, false);
    JsNodeVec expressions = JSP_NVEC_INIT;
    JsNode *curElt = JSP_V(p, parseTemplateElement)(p, isTagged);
    JsNodeVec quasis = JSP_NVEC_INIT;
    jsp_nvec_push(p, &quasis, curElt);
    while (!jn_has(curElt, JS_FLAG_TAIL)) {
        if (p->type == &jt_eof) jsp_raise(p, p->pos, SV_LIT("Unterminated template literal"));
        jsp_expect(p, &jt_dollarBraceL);
        JsNode *e = JSP_V(p, parseExpression)(p, JSP_FORINIT_NO, NULL);
        jsp_nvec_push(p, &expressions, e);
        jsp_expect(p, &jt_braceR);
        curElt = JSP_V(p, parseTemplateElement)(p, isTagged);
        jsp_nvec_push(p, &quasis, curElt);
    }
    JSP_V(p, next)(p, false);
    jn_expressions(node) = jsp_list(p, &expressions);
    jn_quasis(node) = jsp_list(p, &quasis);
    return jsp_finishNode(p, node, JSN_TemplateLiteral);
}

bool jsp_isAsyncProp(JsParser *p, JsNode *prop) {
    return !jn_has(prop, JS_FLAG_COMPUTED) && jn_key(prop)->type == JSN_Identifier &&
           sv_eq_cstr(jn_key(prop)->str, "async") &&
           (p->type == &jt_name || p->type == &jt_num || p->type == &jt_string || p->type == &jt_bracketL ||
            p->type->keyword || (p->ecmaVersion >= 9 && p->type == &jt_star)) &&
           !jsp_lineBreakIn(p, p->lastTokEnd, p->start);
}

JsNode *jsp_parseObj(JsParser *p, bool isPattern, JspDestructuringErrors *r) {
    JsNode *node = jsp_startNode(p);
    bool first = true;
    JspPropHash propHash;
    memset(&propHash, 0, sizeof propHash);
    JsNodeVec props = JSP_NVEC_INIT;
    JSP_V(p, next)(p, false);
    while (!jsp_eat(p, &jt_braceR)) {
        if (!first) {
            jsp_expect(p, &jt_comma);
            if (p->ecmaVersion >= 5 && jsp_afterTrailingComma(p, &jt_braceR, false)) break;
        } else {
            first = false;
        }
        JsNode *prop = JSP_V(p, parseProperty)(p, isPattern, r);
        if (!isPattern) jsp_checkPropClash(p, prop, &propHash, r);
        jsp_nvec_push(p, &props, prop);
    }
    jn_properties(node) = jsp_list(p, &props);
    return jsp_finishNode(p, node, isPattern ? JSN_ObjectPattern : JSN_ObjectExpression);
}

JsNode *jsp_parseProperty(JsParser *p, bool isPattern, JspDestructuringErrors *r) {
    JsNode *prop = jsp_startNode(p);
    bool isGenerator = false, isAsync = false;
    int startPos = 0;
    JsPos sLoc = {1, 0};
    if (p->ecmaVersion >= 9 && jsp_eat(p, &jt_ellipsis)) {
        if (isPattern) {
            jn_argument(prop) = JSP_V(p, parseIdent)(p, false);
            if (p->type == &jt_comma)
                JSP_V(p, raiseRecoverable)(p, p->start, SV_LIT("Comma is not permitted after the rest element"));
            return jsp_finishNode(p, prop, JSN_RestElement);
        }
        jn_argument(prop) = JSP_V(p, parseMaybeAssign)(p, JSP_FORINIT_NO, r, false);
        if (p->type == &jt_comma && r && r->trailingComma < 0) r->trailingComma = p->start;
        return jsp_finishNode(p, prop, JSN_SpreadElement);
    }
    if (p->ecmaVersion >= 6) {
        jn_set(prop, JS_FLAG_METHOD, false);
        jn_set(prop, JS_FLAG_SHORTHAND, false);
        if (isPattern || r) {
            startPos = p->start;
            sLoc = p->startLoc;
        }
        if (!isPattern) isGenerator = jsp_eat(p, &jt_star);
    }
    bool hadEsc = p->containsEsc;
    JSP_V(p, parsePropertyName)(p, prop);
    if (!isPattern && !hadEsc && p->ecmaVersion >= 8 && !isGenerator && jsp_isAsyncProp(p, prop)) {
        isAsync = true;
        isGenerator = p->ecmaVersion >= 9 && jsp_eat(p, &jt_star);
        JSP_V(p, parsePropertyName)(p, prop);
    } else {
        isAsync = false;
    }
    JSP_V(p, parsePropertyValue)(p, prop, isPattern, isGenerator, isAsync, startPos, sLoc, r, hadEsc);
    return jsp_finishNode(p, prop, JSN_Property);
}

void jsp_parseGetterSetter(JsParser *p, JsNode *prop) {
    StrView kind = sv_eq_cstr(jn_key(prop)->str, "get") ? SV_LIT("get") : SV_LIT("set");
    JSP_V(p, parsePropertyName)(p, prop);
    jn_value(prop) = JSP_V(p, parseMethod)(p, false, false, false);
    prop->kind = kind;
    size_t paramCount = sv_eq_cstr(kind, "get") ? 0 : 1;
    JsNode *v = jn_value(prop);
    if (jn_params(v).count != paramCount) {
        int s = (int)v->ustart;
        if (sv_eq_cstr(kind, "get"))
            JSP_V(p, raiseRecoverable)(p, s, SV_LIT("getter should have no params"));
        else
            JSP_V(p, raiseRecoverable)(p, s, SV_LIT("setter should have exactly one param"));
    } else if (sv_eq_cstr(kind, "set") && jn_params(v).items[0]->type == JSN_RestElement) {
        JSP_V(p, raiseRecoverable)(p, (int)jn_params(v).items[0]->ustart, SV_LIT("Setter cannot use rest params"));
    }
}

void jsp_parsePropertyValue(JsParser *p, JsNode *prop, bool isPattern, bool isGenerator, bool isAsync, int startPos,
                            JsPos sLoc, JspDestructuringErrors *r, bool hadEsc) {
    if ((isGenerator || isAsync) && p->type == &jt_colon) jsp_unexpected(p, -1);
    if (jsp_eat(p, &jt_colon)) {
        jn_value(prop) = isPattern ? JSP_V(p, parseMaybeDefault)(p, p->start, p->startLoc, NULL)
                                   : JSP_V(p, parseMaybeAssign)(p, JSP_FORINIT_NO, r, false);
        prop->kind = SV_LIT("init");
    } else if (p->ecmaVersion >= 6 && p->type == &jt_parenL) {
        if (isPattern) jsp_unexpected(p, -1);
        jn_set(prop, JS_FLAG_METHOD, true);
        jn_value(prop) = JSP_V(p, parseMethod)(p, isGenerator, isAsync, false);
        prop->kind = SV_LIT("init");
    } else if (!isPattern && !hadEsc && p->ecmaVersion >= 5 && !jn_has(prop, JS_FLAG_COMPUTED) &&
               jn_key(prop)->type == JSN_Identifier &&
               (sv_eq_cstr(jn_key(prop)->str, "get") || sv_eq_cstr(jn_key(prop)->str, "set")) &&
               (p->type != &jt_comma && p->type != &jt_braceR && p->type != &jt_eq)) {
        if (isGenerator || isAsync) jsp_unexpected(p, -1);
        JSP_V(p, parseGetterSetter)(p, prop);
    } else if (p->ecmaVersion >= 6 && !jn_has(prop, JS_FLAG_COMPUTED) && jn_key(prop)->type == JSN_Identifier) {
        if (isGenerator || isAsync) jsp_unexpected(p, -1);
        JSP_V(p, checkUnreserved)(p, jn_key(prop));
        if (sv_eq_cstr(jn_key(prop)->str, "await") && !p->awaitIdentPos) p->awaitIdentPos = startPos;
        if (isPattern) {
            jn_value(prop) = JSP_V(p, parseMaybeDefault)(p, startPos, sLoc, jsp_copyNode(p, jn_key(prop)));
        } else if (p->type == &jt_eq && r) {
            if (r->shorthandAssign < 0) r->shorthandAssign = p->start;
            jn_value(prop) = JSP_V(p, parseMaybeDefault)(p, startPos, sLoc, jsp_copyNode(p, jn_key(prop)));
        } else {
            jn_value(prop) = jsp_copyNode(p, jn_key(prop));
        }
        prop->kind = SV_LIT("init");
        jn_set(prop, JS_FLAG_SHORTHAND, true);
    } else {
        jsp_unexpected(p, -1);
    }
}

JsNode *jsp_parsePropertyName(JsParser *p, JsNode *prop) {
    if (p->ecmaVersion >= 6) {
        if (jsp_eat(p, &jt_bracketL)) {
            jn_set(prop, JS_FLAG_COMPUTED, true);
            jn_key(prop) = JSP_V(p, parseMaybeAssign)(p, JSP_FORINIT_NO, NULL, false);
            jsp_expect(p, &jt_bracketR);
            return jn_key(prop);
        }
        jn_set(prop, JS_FLAG_COMPUTED, false);
    }
    return jn_key(prop) = p->type == &jt_num || p->type == &jt_string
                              ? JSP_V(p, parseExprAtom)(p, NULL, JSP_FORINIT_NO, false)
                              : JSP_V(p, parseIdent)(p, true);
}

void jsp_initFunction(JsParser *p, JsNode *node) {
    jn_id(node) = NULL;
    if (p->ecmaVersion >= 6) {
        jn_set(node, JS_FLAG_GENERATOR, false);
        jn_set(node, JS_FLAG_EXPRESSION, false);
    }
    if (p->ecmaVersion >= 8) jn_set(node, JS_FLAG_ASYNC, false);
}

JsNode *jsp_parseMethod(JsParser *p, bool isGenerator, bool isAsync, bool allowDirectSuper) {
    JsNode *node = jsp_startNode(p);
    int oldYieldPos = p->yieldPos, oldAwaitPos = p->awaitPos, oldAwaitIdentPos = p->awaitIdentPos;
    jsp_initFunction(p, node);
    if (p->ecmaVersion >= 6) jn_set(node, JS_FLAG_GENERATOR, isGenerator);
    if (p->ecmaVersion >= 8) jn_set(node, JS_FLAG_ASYNC, isAsync);
    p->yieldPos = 0;
    p->awaitPos = 0;
    p->awaitIdentPos = 0;
    jsp_enterScope(p, SCOPE_FUNCTION | (isAsync ? SCOPE_ASYNC : 0) | (jn_has(node, JS_FLAG_GENERATOR) ? SCOPE_GENERATOR : 0) |
                          SCOPE_SUPER | (allowDirectSuper ? SCOPE_DIRECT_SUPER : 0));
    jsp_expect(p, &jt_parenL);
    JsNodeVec params = JSP_V(p, parseBindingList)(p, &jt_parenR, false, p->ecmaVersion >= 8, false);
    jn_params(node) = jsp_list(p, &params);
    JSP_V(p, checkYieldAwaitInDefaultParams)(p);
    JSP_V(p, parseFunctionBody)(p, node, false, true, JSP_FORINIT_NO);
    p->yieldPos = oldYieldPos;
    p->awaitPos = oldAwaitPos;
    p->awaitIdentPos = oldAwaitIdentPos;
    return jsp_finishNode(p, node, JSN_FunctionExpression);
}

JsNode *jsp_parseArrowExpression(JsParser *p, JsNode *node, JsNodeVec *params, bool isAsync, JspForInit forInit) {
    int oldYieldPos = p->yieldPos, oldAwaitPos = p->awaitPos, oldAwaitIdentPos = p->awaitIdentPos;
    jsp_enterScope(p, SCOPE_FUNCTION | (isAsync ? SCOPE_ASYNC : 0) | SCOPE_ARROW);
    jsp_initFunction(p, node);
    if (p->ecmaVersion >= 8) jn_set(node, JS_FLAG_ASYNC, isAsync);
    p->yieldPos = 0;
    p->awaitPos = 0;
    p->awaitIdentPos = 0;
    JSP_V(p, toAssignableList)(p, params->items, params->len, true);
    jn_params(node) = jsp_list(p, params);
    JSP_V(p, parseFunctionBody)(p, node, true, false, forInit);
    p->yieldPos = oldYieldPos;
    p->awaitPos = oldAwaitPos;
    p->awaitIdentPos = oldAwaitIdentPos;
    return jsp_finishNode(p, node, JSN_ArrowFunctionExpression);
}

// The function's outer labels, moved aside while its body parses (the C++
// std::vector oldLabels). A throw only frees them: labels is left as the
// body had it, as the C++ unwinding left it.
typedef struct LabelsSave {
    JspUnwind u;
    JspLabel *items;
    size_t len, cap;
} LabelsSave;

static void labels_save_unwind(JsParser *p, JspUnwind *self) {
    (void)p;
    LabelsSave *s = (LabelsSave *)self;
    free(s->items);
}

void jsp_parseFunctionBody(JsParser *p, JsNode *node, bool isArrowFunction, bool isMethod, JspForInit forInit) {
    bool isExpression = isArrowFunction && p->type != &jt_braceL;
    bool oldStrict = p->strict, useStrict = false;
    if (isExpression) {
        jn_body(node) = JSP_V(p, parseMaybeAssign)(p, forInit, NULL, false);
        jn_set(node, JS_FLAG_EXPRESSION, true);
        jsp_checkParams(p, node, false);
    } else {
        bool nonSimple = p->ecmaVersion >= 7 && !jsp_isSimpleParamList(p, &jn_params(node));
        if (!oldStrict || nonSimple) {
            useStrict = !p->neverStrict && jsp_strictDirective(p, p->end);
            if (useStrict && nonSimple)
                JSP_V(p, raiseRecoverable)(
                    p, (int)node->ustart,
                    SV_LIT("Illegal 'use strict' directive in function with non-simple parameter list"));
        }
        LabelsSave oldLabels;
        oldLabels.items = p->labels.items;
        oldLabels.len = p->labels.len;
        oldLabels.cap = p->labels.cap;
        p->labels.items = NULL;
        p->labels.len = 0;
        p->labels.cap = 0;
        jsp_unwind_push(p, &oldLabels.u, labels_save_unwind);
        if (useStrict) p->strict = true;
        jsp_checkParams(p, node,
                        !oldStrict && !useStrict && !isArrowFunction && !isMethod &&
                            jsp_isSimpleParamList(p, &jn_params(node)));
        if (p->strict && jn_id(node)) JSP_V(p, checkLValSimple)(p, jn_id(node), BIND_OUTSIDE, NULL);
        jn_body(node) = JSP_V(p, parseBlock)(p, false, NULL, useStrict && !oldStrict);
        jn_set(node, JS_FLAG_EXPRESSION, false);
        jsp_adaptDirectivePrologue(p, &jn_body_list(jn_body(node)));
        jsp_unwind_pop(p, &oldLabels.u);
        free(p->labels.items);
        p->labels.items = oldLabels.items;
        p->labels.len = oldLabels.len;
        p->labels.cap = oldLabels.cap;
    }
    jsp_exitScope(p);
}

bool jsp_isSimpleParamList(JsParser *p, const JsNodeList *params) {
    (void)p;
    for (uint32_t i = 0; i < params->count; i++)
        if (params->items[i]->type != JSN_Identifier) return false;
    return true;
}

void jsp_checkParams(JsParser *p, JsNode *node, bool allowDuplicates) {
    JspSvVec nameHash = JSP_SVVEC_INIT;
    JsNodeList params = jn_params(node);
    for (uint32_t i = 0; i < params.count; i++)
        JSP_V(p, checkLValInnerPattern)(p, params.items[i], BIND_VAR, allowDuplicates ? NULL : &nameHash);
}

JsNodeVec jsp_parseExprList(JsParser *p, const JsTokenType *close, bool allowTrailingComma, bool allowEmpty,
                            JspDestructuringErrors *r) {
    JsNodeVec elts = JSP_NVEC_INIT;
    bool first = true;
    while (!jsp_eat(p, close)) {
        if (!first) {
            jsp_expect(p, &jt_comma);
            if (allowTrailingComma && jsp_afterTrailingComma(p, close, false)) break;
        } else {
            first = false;
        }
        JsNode *elt;
        if (allowEmpty && p->type == &jt_comma) {
            elt = NULL;
        } else if (p->type == &jt_ellipsis) {
            elt = JSP_V(p, parseSpread)(p, r);
            if (r && p->type == &jt_comma && r->trailingComma < 0) r->trailingComma = p->start;
        } else {
            elt = JSP_V(p, parseMaybeAssign)(p, JSP_FORINIT_NO, r, false);
        }
        jsp_nvec_push(p, &elts, elt);
    }
    return elts;
}

void jsp_checkUnreserved(JsParser *p, JsNode *ref) {
    int s = (int)ref->ustart, e = (int)ref->uend;
    StrView name = ref->str;
    if (jsp_inGenerator(p) && sv_eq_cstr(name, "yield"))
        JSP_V(p, raiseRecoverable)(p, s, SV_LIT("Cannot use 'yield' as identifier inside a generator"));
    if (jsp_inAsync(p) && sv_eq_cstr(name, "await"))
        JSP_V(p, raiseRecoverable)(p, s, SV_LIT("Cannot use 'await' as identifier inside an async function"));
    if (!(jsp_currentThisScope(p)->flags & SCOPE_VAR) && sv_eq_cstr(name, "arguments"))
        JSP_V(p, raiseRecoverable)(p, s, SV_LIT("Cannot use 'arguments' in class field initializer"));
    if (jsp_inClassStaticBlock(p) && (sv_eq_cstr(name, "arguments") || sv_eq_cstr(name, "await")))
        jsp_raise(p, s, jsp_cat(p, 3, SV_LIT("Cannot use "), name, SV_LIT(" in class static initialization block")));
    if (jsp_isKeywordWord(p, name)) jsp_raise(p, s, jsp_cat(p, 3, SV_LIT("Unexpected keyword '"), name, SV_LIT("'")));
    if (p->ecmaVersion < 6) {
        JspU16View sl = jsp_slice(p, s, e);
        for (size_t i = 0; i < sl.len; i++)
            if (sl.ptr[i] == '\\') return;
    }
    if (jsp_inList(p->strict ? &p->reservedWordsStrict : &p->reservedWords, name)) {
        if (!jsp_inAsync(p) && sv_eq_cstr(name, "await"))
            JSP_V(p, raiseRecoverable)(p, s, SV_LIT("Cannot use keyword 'await' outside an async function"));
        JSP_V(p, raiseRecoverable)(p, s, jsp_cat(p, 3, SV_LIT("The keyword '"), name, SV_LIT("' is reserved")));
    }
}

JsNode *jsp_parseIdent(JsParser *p, bool liberal) {
    JsNode *node = JSP_V(p, parseIdentNode)(p);
    JSP_V(p, next)(p, liberal);
    jsp_finishNode(p, node, JSN_Identifier);
    if (!liberal) {
        JSP_V(p, checkUnreserved)(p, node);
        if (sv_eq_cstr(node->str, "await") && !p->awaitIdentPos) p->awaitIdentPos = (int)node->ustart;
    }
    return node;
}

JsNode *jsp_parseIdentNode(JsParser *p) {
    JsNode *node = jsp_startNode(p);
    if (p->type == &jt_name) {
        node->str = jsp_str(p, value_view(p));
    } else if (p->type->keyword) {
        node->str = sv_from_cstr(p->type->keyword);
        if ((sv_eq_cstr(node->str, "class") || sv_eq_cstr(node->str, "function")) &&
            (p->lastTokEnd != p->lastTokStart + 1 || jsp_charAt(p, p->lastTokStart) != 46)) {
            if (p->context.len) p->context.len--;
        }
        p->type = &jt_name;
    } else {
        jsp_unexpected(p, -1);
    }
    return node;
}

JsNode *jsp_parsePrivateIdent(JsParser *p) {
    JsNode *node = jsp_startNode(p);
    if (p->type == &jt_privateId)
        node->str = jsp_str(p, value_view(p));
    else
        jsp_unexpected(p, -1);
    JSP_V(p, next)(p, false);
    jsp_finishNode(p, node, JSN_PrivateIdentifier);
    if (p->checkPrivateFields) {
        if (p->privateNameStack.len == 0)
            jsp_raise(p, (int)node->ustart,
                      jsp_cat(p, 3, SV_LIT("Private field '#"), node->str,
                              SV_LIT("' must be declared in an enclosing class")));
        JspPrivateNameScope *ps = &p->privateNameStack.items[p->privateNameStack.len - 1];
        array_push(&ps->used, node);
    }
    return node;
}

JsNode *jsp_parseYield(JsParser *p, JspForInit forInit) {
    if (!p->yieldPos) p->yieldPos = p->start;
    JsNode *node = jsp_startNode(p);
    JSP_V(p, next)(p, false);
    if (p->type == &jt_semi || jsp_canInsertSemicolon(p) || (p->type != &jt_star && !p->type->startsExpr)) {
        jn_set(node, JS_FLAG_DELEGATE, false);
        jn_argument(node) = NULL;
    } else {
        jn_set(node, JS_FLAG_DELEGATE, jsp_eat(p, &jt_star));
        jn_argument(node) = JSP_V(p, parseMaybeAssign)(p, forInit, NULL, false);
    }
    return jsp_finishNode(p, node, JSN_YieldExpression);
}

JsNode *jsp_parseAwait(JsParser *p, JspForInit forInit) {
    if (!p->awaitPos) p->awaitPos = p->start;
    JsNode *node = jsp_startNode(p);
    JSP_V(p, next)(p, false);
    jn_argument(node) = JSP_V(p, parseMaybeUnary)(p, NULL, true, false, forInit);
    return jsp_finishNode(p, node, JSN_AwaitExpression);
}
