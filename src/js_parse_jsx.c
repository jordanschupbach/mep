// Port of acorn-jsx 5.3.2 (MIT), with its default options
// (allowNamespaces: true, allowNamespacedObjects: false).

#include <math.h>
#include <string.h>

#include "js_parse_parser.h"

static bool IsNewLineCh(int ch) { return ch == 10 || ch == 13 || ch == 0x2028 || ch == 0x2029; }

static bool AllMatch(const uint16_t *s, size_t n, bool hex) {
    if (n == 0) return false;
    for (size_t i = 0; i < n; i++) {
        uint16_t c = s[i];
        bool ok = (c >= '0' && c <= '9') || (hex && ((c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F')));
        if (!ok) return false;
    }
    return true;
}

// String.fromCharCode(parseInt(s, radix)) for an all-digit s.
static uint16_t FromCharCodeParse(const uint16_t *s, size_t n, int radix) {
    double v = 0;
    for (size_t i = 0; i < n; i++) {
        int c = s[i];
        int d = c <= '9' ? c - '0' : (c | 0x20) - 'a' + 10;
        v = v * radix + d;
    }
    // ToUint16
    double m = fmod(v, 65536.0);
    return (uint16_t)(uint32_t)m;
}

// getQualifiedJSXName; false for acorn's undefined. The name goes in p->tmp.
static bool QualifiedName(JsParser *p, JsNode *object, StrView *out) {
    if (!object) return false;
    if (object->type == JSN_JSXIdentifier) {
        *out = object->str;
        return true;
    }
    if (object->type == JSN_JSXNamespacedName) {
        *out = jsp_cat(p, 3, jn_nspace(object)->str, SV_LIT(":"), jn_name(object)->str);
        return true;
    }
    if (object->type == JSN_JSXMemberExpression) {
        StrView a, b;
        if (!QualifiedName(p, jn_object(object), &a)) a = SV_LIT("undefined");
        if (!QualifiedName(p, jn_property(object), &b)) b = SV_LIT("undefined");
        *out = jsp_cat(p, 3, a, SV_LIT("."), b);
        return true;
    }
    return false;
}

// The JSX text buffers: p->buf16[2] (the tokenizer uses [0] and [1]).
void jsxp_jsx_readToken(JsParser *p) {
    JspU16Buf *outStr = &p->buf16[2];
    outStr->len = 0;
    int chunkStart = p->pos;
    for (;;) {
        if (p->pos >= p->inputLen) jsp_raise(p, p->start, SV_LIT("Unterminated JSX contents"));
        int ch = p->input[p->pos];
        switch (ch) {
        case 60:
        case 123:
            if (p->pos == p->start) {
                if (ch == 60 && p->exprAllowed) {
                    ++p->pos;
                    jsp_finishToken(p, &jt_jsxTagStart);
                    return;
                }
                JSP_V(p, getTokenFromCode)(p, ch);
                return;
            }
            jsp_u16_append(outStr, jsp_slice(p, chunkStart, p->pos));
            jsp_finishToken_val(p, &jt_jsxText, jsp_u16_view(outStr));
            return;
        case 38:
            jsp_u16_append(outStr, jsp_slice(p, chunkStart, p->pos));
            jsxp_jsx_readEntity(p, outStr);
            chunkStart = p->pos;
            break;
        case 62:
        case 125: {
            StrView c = ch == 62 ? SV_LIT(">") : SV_LIT("}");
            jsp_raise(p, p->pos,
                      jsp_cat(p, 7, SV_LIT("Unexpected token `"), c, SV_LIT("`. Did you mean `"),
                              ch == 62 ? SV_LIT("&gt;") : SV_LIT("&rbrace;"), SV_LIT("` or `{\""), c, SV_LIT("\"}`?")));
        }
        default:
            if (IsNewLineCh(ch)) {
                jsp_u16_append(outStr, jsp_slice(p, chunkStart, p->pos));
                jsxp_jsx_readNewLine(p, true, outStr);
                chunkStart = p->pos;
            } else {
                ++p->pos;
            }
        }
    }
}

void jsxp_jsx_readNewLine(JsParser *p, bool normalizeCRLF, JspU16Buf *out) {
    int ch = p->input[p->pos];
    ++p->pos;
    if (ch == 13 && jsp_charAt(p, p->pos) == 10) {
        ++p->pos;
        if (!normalizeCRLF) jsp_u16_push(out, '\r');
        jsp_u16_push(out, '\n');
    } else {
        jsp_u16_push(out, (uint16_t)ch);
    }
    ++p->curLine;
    p->lineStart = p->pos;
}

void jsxp_jsx_readString(JsParser *p, int quote) {
    JspU16Buf *o = &p->buf16[2];
    o->len = 0;
    int chunkStart = ++p->pos;
    for (;;) {
        if (p->pos >= p->inputLen) jsp_raise(p, p->start, SV_LIT("Unterminated string constant"));
        int ch = p->input[p->pos];
        if (ch == quote) break;
        if (ch == 38) {
            jsp_u16_append(o, jsp_slice(p, chunkStart, p->pos));
            jsxp_jsx_readEntity(p, o);
            chunkStart = p->pos;
        } else if (IsNewLineCh(ch)) {
            jsp_u16_append(o, jsp_slice(p, chunkStart, p->pos));
            jsxp_jsx_readNewLine(p, false, o);
            chunkStart = p->pos;
        } else {
            ++p->pos;
        }
    }
    jsp_u16_append(o, jsp_slice(p, chunkStart, p->pos++));
    jsp_finishToken_val(p, &jt_string, jsp_u16_view(o));
}

static void push_ascii(JspU16Buf *out, const char *s) {
    for (; *s; s++) jsp_u16_push(out, (uint16_t)(unsigned char)*s);
}

void jsxp_jsx_readEntity(JsParser *p, JspU16Buf *out) {
    uint16_t s[16];  // at most 10 characters are read
    size_t sn = 0;
    int count = 0;
    if (jsp_charAt(p, p->pos) != '&') jsp_raise(p, p->pos, SV_LIT("Entity must start with an ampersand"));
    int startPos = ++p->pos;
    while (p->pos < p->inputLen && count++ < 10) {
        uint16_t ch = p->input[p->pos++];
        if (ch == ';') {
            JspU16View sv = {s, sn};
            if (sn > 0 && s[0] == '#') {
                if (sn > 1 && s[1] == 'x') {
                    if (AllMatch(s + 2, sn - 2, true)) {
                        jsp_u16_push(out, FromCharCodeParse(s + 2, sn - 2, 16));
                        return;
                    }
                } else {
                    if (AllMatch(s + 1, sn - 1, false)) {
                        jsp_u16_push(out, FromCharCodeParse(s + 1, sn - 1, 10));
                        return;
                    }
                }
            } else {
                int code = js_xhtml_entity_code(sv);
                if (code >= 0) {
                    jsp_u16_push(out, (uint16_t)code);
                    return;
                } else if (jsp_u16_eq_ascii(sv, "toString") || jsp_u16_eq_ascii(sv, "valueOf")) {
                    // XHTMLEntities is a plain object: inherited methods
                    // stringify as functions.
                    push_ascii(out, "function ");
                    jsp_u16_append(out, sv);
                    push_ascii(out, "() { [native code] }");
                    return;
                } else if (jsp_u16_eq_ascii(sv, "__proto__")) {
                    push_ascii(out, "[object Object]");
                    return;
                }
            }
            break;
        }
        s[sn++] = ch;
    }
    p->pos = startPos;
    jsp_u16_push(out, '&');
}

void jsxp_jsx_readWord(JsParser *p) {
    int ch;
    int s = p->pos;
    do {
        ch = jsp_charAt(p, ++p->pos);
    } while ((ch >= 0 && js_is_identifier_char(ch, true)) || ch == 45);
    jsp_finishToken_val(p, &jt_jsxName, jsp_slice(p, s, p->pos));
}

JsNode *jsxp_jsx_parseIdentifier(JsParser *p) {
    JsNode *node = jsp_startNode(p);
    if (p->type == &jt_jsxName)
        node->str = jsp_str(p, str_view(&p->value));
    else if (p->type->keyword)
        node->str = sv_from_cstr(p->type->keyword);
    else
        jsp_unexpected(p, -1);
    JSP_V(p, next)(p, false);
    return jsp_finishNode(p, node, JSN_JSXIdentifier);
}

JsNode *jsxp_jsx_parseNamespacedName(JsParser *p) {
    int startPos = p->start;
    JsPos sLoc = p->startLoc;
    JsNode *nm = jsxp_jsx_parseIdentifier(p);
    if (!jsp_eat(p, &jt_colon)) return nm;
    JsNode *node = jsp_startNodeAt(p, startPos, sLoc);
    jn_nspace(node) = nm;
    jn_name(node) = jsxp_jsx_parseIdentifier(p);
    return jsp_finishNode(p, node, JSN_JSXNamespacedName);
}

JsNode *jsxp_jsx_parseElementName(JsParser *p) {
    if (p->type == &jt_jsxTagEnd) return NULL;
    int startPos = p->start;
    JsPos sLoc = p->startLoc;
    JsNode *node = jsxp_jsx_parseNamespacedName(p);
    if (p->type == &jt_dot && node->type == JSN_JSXNamespacedName) jsp_unexpected(p, -1);
    while (jsp_eat(p, &jt_dot)) {
        JsNode *newNode = jsp_startNodeAt(p, startPos, sLoc);
        jn_object(newNode) = node;
        jn_property(newNode) = jsxp_jsx_parseIdentifier(p);
        node = jsp_finishNode(p, newNode, JSN_JSXMemberExpression);
    }
    return node;
}

JsNode *jsxp_jsx_parseAttributeValue(JsParser *p) {
    if (p->type == &jt_braceL) {
        JsNode *node = JSP_V(p, jsx_parseExpressionContainer)(p);
        if (jn_expression(node)->type == JSN_JSXEmptyExpression)
            jsp_raise(p, (int)node->ustart, SV_LIT("JSX attributes must only be assigned a non-empty expression"));
        return node;
    }
    if (p->type == &jt_jsxTagStart || p->type == &jt_string)
        return JSP_V(p, parseExprAtom)(p, NULL, JSP_FORINIT_NO, false);
    jsp_raise(p, p->start, SV_LIT("JSX value should be either an expression or a quoted JSX text"));
}

JsNode *jsxp_jsx_parseEmptyExpression(JsParser *p) {
    JsNode *node = jsp_startNodeAt(p, p->lastTokEnd, p->lastTokEndLoc);
    return jsp_finishNodeAt(p, node, JSN_JSXEmptyExpression, p->start, p->startLoc);
}

JsNode *jsxp_jsx_parseExpressionContainer(JsParser *p) {
    JsNode *node = jsp_startNode(p);
    JSP_V(p, next)(p, false);
    jn_expression(node) = p->type == &jt_braceR ? jsxp_jsx_parseEmptyExpression(p)
                                                : JSP_V(p, parseExpression)(p, JSP_FORINIT_NO, NULL);
    jsp_expect(p, &jt_braceR);
    return jsp_finishNode(p, node, JSN_JSXExpressionContainer);
}

JsNode *jsxp_jsx_parseAttribute(JsParser *p) {
    JsNode *node = jsp_startNode(p);
    if (jsp_eat(p, &jt_braceL)) {
        jsp_expect(p, &jt_ellipsis);
        jn_argument(node) = JSP_V(p, parseMaybeAssign)(p, JSP_FORINIT_NO, NULL, false);
        jsp_expect(p, &jt_braceR);
        return jsp_finishNode(p, node, JSN_JSXSpreadAttribute);
    }
    jn_name(node) = jsxp_jsx_parseNamespacedName(p);
    jn_value(node) = jsp_eat(p, &jt_eq) ? JSP_V(p, jsx_parseAttributeValue)(p) : NULL;
    return jsp_finishNode(p, node, JSN_JSXAttribute);
}

JsNode *jsxp_jsx_parseOpeningElementAt(JsParser *p, int startPos, JsPos sLoc) {
    JsNode *node = jsp_startNodeAt(p, startPos, sLoc);
    JsNodeVec attributes = JSP_NVEC_INIT;
    JsNode *nodeName = jsxp_jsx_parseElementName(p);
    if (nodeName) jn_name(node) = nodeName;
    while (p->type != &jt_slash && p->type != &jt_jsxTagEnd) jsp_nvec_push(p, &attributes, jsxp_jsx_parseAttribute(p));
    jn_attributes(node) = jsp_list(p, &attributes);
    jn_set(node, JS_FLAG_SELF_CLOSING, jsp_eat(p, &jt_slash));
    jsp_expect(p, &jt_jsxTagEnd);
    return jsp_finishNode(p, node, nodeName ? JSN_JSXOpeningElement : JSN_JSXOpeningFragment);
}

JsNode *jsxp_jsx_parseClosingElementAt(JsParser *p, int startPos, JsPos sLoc) {
    JsNode *node = jsp_startNodeAt(p, startPos, sLoc);
    JsNode *nodeName = jsxp_jsx_parseElementName(p);
    if (nodeName) jn_name(node) = nodeName;
    jsp_expect(p, &jt_jsxTagEnd);
    return jsp_finishNode(p, node, nodeName ? JSN_JSXClosingElement : JSN_JSXClosingFragment);
}

static JsNode *parseElementAtBody(JsParser *p, int startPos, JsPos sLoc) {
    JsNode *node = jsp_startNodeAt(p, startPos, sLoc);
    JsNodeVec children = JSP_NVEC_INIT;
    JsNode *openingElement = JSP_V(p, jsx_parseOpeningElementAt)(p, startPos, sLoc);
    JsNode *closingElement = NULL;
    if (!jn_has(openingElement, JS_FLAG_SELF_CLOSING)) {
        bool done = false;
        while (!done) {
            if (p->type == &jt_jsxTagStart) {
                startPos = p->start;
                sLoc = p->startLoc;
                JSP_V(p, next)(p, false);
                if (jsp_eat(p, &jt_slash)) {
                    closingElement = jsxp_jsx_parseClosingElementAt(p, startPos, sLoc);
                    done = true;
                } else {
                    jsp_nvec_push(p, &children, jsxp_jsx_parseElementAt(p, startPos, sLoc));
                }
            } else if (p->type == &jt_jsxText) {
                jsp_nvec_push(p, &children, JSP_V(p, parseExprAtom)(p, NULL, JSP_FORINIT_NO, false));
            } else if (p->type == &jt_braceL) {
                jsp_nvec_push(p, &children, JSP_V(p, jsx_parseExpressionContainer)(p));
            } else {
                jsp_unexpected(p, -1);
            }
        }
        StrView closingName = SV_LIT(""), openingName = SV_LIT("");
        bool hasClosing = QualifiedName(p, jn_name(closingElement), &closingName);
        bool hasOpening = QualifiedName(p, jn_name(openingElement), &openingName);
        if (hasClosing != hasOpening || !sv_eq(closingName, openingName))
            jsp_raise(p, (int)closingElement->ustart,
                      jsp_cat(p, 3, SV_LIT("Expected corresponding JSX closing tag for <"),
                              hasOpening ? openingName : SV_LIT("undefined"), SV_LIT(">")));
    }
    bool isElement = jn_name(openingElement) != NULL;
    jn_opening(node) = openingElement;
    jn_closing(node) = closingElement;
    jn_children(node) = jsp_list(p, &children);
    if (p->type == &jt_relational && jsp_value_is(p, "<"))
        jsp_raise(p, p->start, SV_LIT("Adjacent JSX elements must be wrapped in an enclosing tag"));
    return jsp_finishNode(p, node, isElement ? JSN_JSXElement : JSN_JSXFragment);
}

JsNode *jsxp_jsx_parseElementAt(JsParser *p, int startPos, JsPos sLoc) {
    JspDepthGuard guard;
    jsp_depth_enter(p, &guard);
    JsNode *r = parseElementAtBody(p, startPos, sLoc);
    jsp_depth_leave(p, &guard);
    return r;
}

JsNode *jsxp_jsx_parseText(JsParser *p) {
    // acorn's parseLiteral(this.value), retyped: raw ending in "n" gets a
    // `bigint` (equal to the value), flagged with JS_LIT_BIGINT.
    JsNode *node = jsp_startNode(p);
    node->str2 = jsp_str(p, str_view(&p->value));
    node->str = jsp_str(p, jsp_sliceStr(p, p->start, p->end));
    node->lit = node->str.len > 0 && node->str.ptr[node->str.len - 1] == 'n' ? JS_LIT_BIGINT : JS_LIT_STRING;
    JSP_V(p, next)(p, false);
    return jsp_finishNode(p, node, JSN_JSXText);
}

JsNode *jsxp_jsx_parseElement(JsParser *p) {
    int startPos = p->start;
    JsPos sLoc = p->startLoc;
    JSP_V(p, next)(p, false);
    return jsxp_jsx_parseElementAt(p, startPos, sLoc);
}

JsNode *jsxp_parseExprAtom(JsParser *p, JspDestructuringErrors *r, JspForInit forInit, bool forNew) {
    (void)forInit;
    (void)forNew;
    if (p->type == &jt_jsxText) return jsxp_jsx_parseText(p);
    if (p->type == &jt_jsxTagStart) return jsxp_jsx_parseElement(p);
    // acorn-jsx passes only refShortHandDefaultPos on: forInit and forNew
    // are dropped.
    return jsp_parseExprAtom(p, r, JSP_FORINIT_NO, false);
}

void jsxp_readToken(JsParser *p, int code) {
    const JsTokContext *ctx = jsp_curContext(p);
    if (ctx == &jc_j_expr) {
        jsxp_jsx_readToken(p);
        return;
    }
    if (ctx == &jc_j_oTag || ctx == &jc_j_cTag) {
        if (js_is_identifier_start(code, true)) {
            jsxp_jsx_readWord(p);
            return;
        }
        if (code == 62) {
            ++p->pos;
            jsp_finishToken(p, &jt_jsxTagEnd);
            return;
        }
        if ((code == 34 || code == 39) && ctx == &jc_j_oTag) {
            jsxp_jsx_readString(p, code);
            return;
        }
    }
    if (code == 60 && p->exprAllowed && jsp_charAt(p, p->pos + 1) != 33) {
        ++p->pos;
        jsp_finishToken(p, &jt_jsxTagStart);
        return;
    }
    jsp_readToken(p, code);
}

void jsxp_updateContext(JsParser *p, const JsTokenType *prevType) {
    if (p->type == &jt_braceL) {
        const JsTokContext *cur = jsp_curContext(p);
        if (cur == &jc_j_oTag)
            array_push(&p->context, &jc_b_expr);
        else if (cur == &jc_j_expr)
            array_push(&p->context, &jc_b_tmpl);
        else
            jsp_updateContext(p, prevType);
        p->exprAllowed = true;
    } else if (p->type == &jt_slash && prevType == &jt_jsxTagStart) {
        p->context.len = p->context.len >= 2 ? p->context.len - 2 : 0;
        array_push(&p->context, &jc_j_cTag);
        p->exprAllowed = false;
    } else {
        jsp_updateContext(p, prevType);
    }
}
