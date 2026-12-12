// Prettier 3.6.2 helpers: src/utils/{skip,has-newline,is-next-line-empty,...}.js,
// src/language-js/utils/index.js and src/language-js/needs-parens.js; also
// the AstPath accessors and the small type helpers of js_format_internal.h.

#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "js_format_internal.h"

// An intended switch fall-through (clang's -Wimplicit-fallthrough wants the
// attribute; GCC accepts a comment too).
#if defined(__GNUC__) || defined(__clang__)
#define JSF_FALLTHROUGH __attribute__((fallthrough))
#else
#define JSF_FALLTHROUGH ((void)0)
#endif

static bool eq(StrView a, const char *b) { return sv_eq_cstr(a, b); }

static uint64_t node_key(const JsNode *n) { return (uint64_t)(uintptr_t)n; }

// ---------------------------------------------------------------- fields

static bool HasBodyList(uint8_t t) {
    switch ((JsNodeType)t) {
        case JSN_Program:
        case JSN_BlockStatement:
        case JSN_ClassBody:
        case JSN_StaticBlock:
        case JSN_TSInterfaceBody:
        case JSN_TSModuleBlock:
            return true;
        default:
            return false;
    }
}

JsNode *jsf_Child(const JsNode *n, JsfKey k) {
    if (!n) return NULL;
    switch (k) {
        case K_id:
        case K_left:
        case K_test:
        case K_object:
        case K_callee:
        case K_key:
        case K_block:
        case K_discriminant:
        case K_tag:
        case K_label:
        case K_argument:
        case K_expression:
        case K_meta:
        case K_openingElement:
        case K_openingFragment:
        case K_local:
        case K_param:
        case K_declaration:
        case K_name:
        case K_typeName:
        case K_objectType:
        case K_checkType:
        case K_typeParameter:
        case K_literal:
        case K_exprName:
        case K_parameterName:
        case K_parameter:
        case K_qualifier:
            return n->kid[0];
        case K_init:
        case K_right:
        case K_property:
        case K_value:
        case K_handler:
        case K_quasi:
        case K_superClass:
        case K_source:
        case K_closingElement:
        case K_closingFragment:
        case K_nspace:
        case K_elementType:
        case K_indexType:
        case K_extendsType:
        case K_constraint:
        case K_initializer:
        case K_moduleReference:
            return n->kid[1];
        case K_consequent:
            return n->type == JSN_SwitchCase ? NULL : n->kid[1];
        case K_update:
        case K_alternate:
        case K_finalizer:
        case K_options:
        case K_exported:
        case K_imported:
        case K_trueType:
        case K_defaultType:
        case K_nameType:
            return n->kid[2];
        case K_falseType:
            return n->kid[3];
        case K_body:
            return HasBodyList(n->type) ? NULL : n->kid[3];
        case K_typeAnnotation:
            return n->ts[0];
        case K_typeParameters:
            return n->ts[1];
        case K_returnType:
            return n->ts[2];
        case K_typeArguments:
            return n->ts[3];
        default:
            return NULL;
    }
}

const JsNodeList *jsf_ListOf(const JsNode *n, JsfKey k) {
    if (!n) return NULL;
    switch (k) {
        case K_body:
            return HasBodyList(n->type) ? &n->list[0] : NULL;
        case K_consequent:
            return n->type == JSN_SwitchCase ? &n->list[0] : NULL;
        case K_params:
        case K_elements:
        case K_properties:
        case K_arguments:
        case K_quasis:
        case K_declarations:
        case K_cases:
        case K_specifiers:
        case K_children:
        case K_types:
        case K_elementTypes:
        case K_members:
        case K_parameters:
        case K_extends_:
            return &n->list[0];
        case K_expressions:
        case K_attributes:
        case K_template_types:
            return &n->list[1];
        case K_decorators:
            return &n->tslist[0];
        case K_implements:
            return &n->tslist[1];
        default:
            return NULL;
    }
}

// ---------------------------------------------------------------- type helpers

bool jsf_Is(const JsNode *n, JsNodeType t) { return n && n->type == t; }
bool jsf_IsStringLiteral(const JsNode *n) { return n && n->type == JSN_Literal && n->lit == JS_LIT_STRING; }
bool jsf_IsNumericLiteral(const JsNode *n) { return n && n->type == JSN_Literal && n->lit == JS_LIT_NUMBER; }
bool jsf_IsRegExpLiteral(const JsNode *n) { return n && n->type == JSN_Literal && n->lit == JS_LIT_REGEXP; }
bool jsf_IsBooleanLiteral(const JsNode *n) { return n && n->type == JSN_Literal && n->lit == JS_LIT_BOOL; }
bool jsf_IsLiteral(const JsNode *n) { return n && n->type == JSN_Literal; }
bool jsf_IsJsxElement(const JsNode *n) { return n && (n->type == JSN_JSXElement || n->type == JSN_JSXFragment); }
bool jsf_IsObjectExpression(const JsNode *n) { return jsf_Is(n, JSN_ObjectExpression); }
bool jsf_IsArrayExpression(const JsNode *n) { return jsf_Is(n, JSN_ArrayExpression); }
bool jsf_IsFunctionOrArrow(const JsNode *n) {
    return n && (n->type == JSN_FunctionExpression || n->type == JSN_ArrowFunctionExpression);
}
bool jsf_IsBinaryish(const JsNode *n) {
    return n && (n->type == JSN_BinaryExpression || n->type == JSN_LogicalExpression);
}
bool jsf_IsSignedNumericLiteral(const JsNode *n) {
    return jsf_Is(n, JSN_UnaryExpression) && (eq(n->op, "+") || eq(n->op, "-")) &&
           jsf_IsNumericLiteral(jn_argument(n));
}
bool jsf_IsConditionalType(const JsNode *n) { return jsf_Is(n, JSN_TSConditionalType); }

// ---------------------------------------------------------------- small helpers

bool jsf_IsMethod(const JsNode *n) {
    return (jn_has(n, JS_FLAG_METHOD) && eq(n->kind, "init")) || eq(n->kind, "get") || eq(n->kind, "set");
}

bool jsf_IsObjectProperty(const JsNode *n) { return n && n->type == JSN_Property && !jsf_IsMethod(n); }

int jsf_GetPrecedence(StrView op) {
    static const char *const kLevels[][6] = {
        {"|>"},        {"??"},       {"||"},         {"&&"}, {"|"}, {"^"}, {"&"}, {"==", "===", "!=", "!=="},
        {"<", ">", "<=", ">=", "in", "instanceof"}, {">>", "<<", ">>>"}, {"+", "-"}, {"*", "/", "%"}, {"**"},
    };
    for (int i = 0; i < 13; i++) {
        for (int j = 0; j < 6; j++) {
            const char *o = kLevels[i][j];
            if (o && eq(op, o)) return i;
        }
    }
    return -1;  // undefined
}

static bool IsEquality(StrView op) { return eq(op, "==") || eq(op, "!=") || eq(op, "===") || eq(op, "!=="); }
static bool IsMultiplicative(StrView op) { return eq(op, "*") || eq(op, "/") || eq(op, "%"); }
static bool IsBitshift(StrView op) { return eq(op, ">>") || eq(op, ">>>") || eq(op, "<<"); }

bool jsf_ShouldFlatten(StrView parent_op, StrView node_op) {
    if (jsf_GetPrecedence(node_op) != jsf_GetPrecedence(parent_op)) return false;
    if (eq(parent_op, "**")) return false;
    if (IsEquality(parent_op) && IsEquality(node_op)) return false;
    if ((eq(node_op, "%") && IsMultiplicative(parent_op)) || (eq(parent_op, "%") && IsMultiplicative(node_op))) {
        return false;
    }
    if (!sv_eq(node_op, parent_op) && IsMultiplicative(node_op) && IsMultiplicative(parent_op)) return false;
    if (IsBitshift(parent_op) && IsBitshift(node_op)) return false;
    return true;
}

bool jsf_IsBitwiseOperator(StrView op) { return IsBitshift(op) || eq(op, "|") || eq(op, "^") || eq(op, "&"); }

bool jsf_IsBlockComment(const JsfComment *c) { return c->block; }
bool jsf_IsLineComment(const JsfComment *c) { return !c->block; }

static bool IsAsciiAlnum(int ch) {
    return (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z');
}

bool jsf_IsTypeCastComment(const JsfComment *c) {
    if (!c->block || c->value.len == 0 || c->value.ptr[0] != '*') return false;
    static const char *const kWords[] = {"@type", "@satisfies"};
    for (size_t w = 0; w < 2; w++) {
        const StrView word = sv_from_cstr(kWords[w]);
        size_t pos = 0;
        while ((pos = sv_find(c->value, word, pos)) != SV_NPOS) {
            const size_t after = pos + word.len;
            const int ch = after < c->value.len ? (unsigned char)c->value.ptr[after] : -1;
            const bool word_char = ch >= 0 && (IsAsciiAlnum(ch) || ch == '_');  // std::isalnum, "C" locale
            if (!word_char) return true;
            pos = after;
        }
    }
    return false;
}

// JavaScript's WhiteSpace + LineTerminator (String.prototype.trim).
static size_t JsSpaceAt(StrView s, size_t i) {
    const unsigned char c = (unsigned char)s.ptr[i];
    if (c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f') return 1;
    if (c == 0xC2 && i + 1 < s.len && (unsigned char)s.ptr[i + 1] == 0xA0) return 2;
    if (c == 0xEF && i + 2 < s.len && (unsigned char)s.ptr[i + 1] == 0xBB && (unsigned char)s.ptr[i + 2] == 0xBF) {
        return 3;
    }
    if (c == 0xE1 && i + 2 < s.len && (unsigned char)s.ptr[i + 1] == 0x9A && (unsigned char)s.ptr[i + 2] == 0x80) {
        return 3;
    }
    if (c == 0xE2 && i + 2 < s.len) {
        const unsigned char b1 = (unsigned char)s.ptr[i + 1];
        const unsigned char b2 = (unsigned char)s.ptr[i + 2];
        if (b1 == 0x80 && ((b2 >= 0x80 && b2 <= 0x8A) || b2 == 0xA8 || b2 == 0xA9 || b2 == 0xAF)) return 3;
        if (b1 == 0x81 && b2 == 0x9F) return 3;
    }
    if (c == 0xE3 && i + 2 < s.len && (unsigned char)s.ptr[i + 1] == 0x80 && (unsigned char)s.ptr[i + 2] == 0x80) {
        return 3;
    }
    return 0;
}

StrView jsf_TrimJs(StrView s) {
    size_t i = 0;
    while (i < s.len) {
        const size_t w = JsSpaceAt(s, i);
        if (!w) break;
        i += w;
    }
    s.ptr += i;
    s.len -= i;
    // trailing: walk back to a char boundary and test
    while (s.len) {
        size_t start = s.len - 1;
        while (start > 0 && ((unsigned char)s.ptr[start] & 0xC0) == 0x80) start--;
        const size_t w = JsSpaceAt(s, start);
        if (w && start + w == s.len) {
            s.len -= w;
        } else {
            break;
        }
    }
    return s;
}

static StrView TrimStartJs(StrView s) {
    size_t i = 0;
    while (i < s.len) {
        const size_t w = JsSpaceAt(s, i);
        if (!w) break;
        i += w;
    }
    return sv_tail(s, i);
}

bool jsf_IsIndentableBlockComment(const JsfComment *c) {
    if (!c->block) return false;
    Str v = STR_INIT;
    str_push(&v, '*');
    str_append(&v, c->value);
    str_push(&v, '*');
    StrView rest = str_view(&v);
    int lines = 0;
    bool ok = true;
    while (true) {
        const size_t nl = sv_find_char(rest, '\n', 0);
        const StrView ln = sv_sub(rest, 0, nl);
        const StrView t = TrimStartJs(ln);
        if (t.len == 0 || t.ptr[0] != '*') {
            ok = false;
            break;
        }
        lines++;
        if (nl == SV_NPOS) break;
        rest = sv_tail(rest, nl + 1);
    }
    str_free(&v);
    return ok && lines > 1;
}

bool jsf_IsPrettierIgnoreComment(const JsfComment *c) {
    return eq(jsf_TrimJs(c->value), "prettier-ignore") && !c->unignore;
}

StrView jsf_Raw(const JsNode *n) { return n->str; }

static bool num_is_digit(const Str *s, size_t i) { return i < s->len && s->ptr[i] >= '0' && s->ptr[i] <= '9'; }

// ^[+-]?[\d.]+ ; returns the end, *p = after the sign.
static size_t num_head_end(const Str *s, size_t *p) {
    *p = 0;
    if (s->len && (s->ptr[0] == '+' || s->ptr[0] == '-')) *p = 1;
    size_t q = *p;
    while (q < s->len && (num_is_digit(s, q) || s->ptr[q] == '.')) q++;
    return q;
}

StrView jsf_PrintNumber(JsfPrinter *pr, StrView raw) {
    if (raw.len == 1) return jsf_strdup(pr, raw);
    Str s = str_from(raw);
    for (size_t i = 0; i < s.len; i++) {
        const char c = s.ptr[i];
        if (c >= 'A' && c <= 'Z') s.ptr[i] = (char)(c - 'A' + 'a');  // std::tolower, "C" locale
    }
    // Remove unnecessary plus and zeroes from scientific notation.
    {
        size_t p;
        const size_t q = num_head_end(&s, &p);
        if (q > p && q < s.len && s.ptr[q] == 'e') {
            size_t r = q + 1;
            bool minus = false;
            if (r < s.len && s.ptr[r] == '+') {
                r++;
            } else if (r < s.len && s.ptr[r] == '-') {
                minus = true;
                r++;
            }
            size_t z = r;
            while (z < s.len && s.ptr[z] == '0') z++;
            bool ok = true;
            if (!num_is_digit(&s, z)) {
                if (z > r) {
                    z--;
                } else {
                    ok = false;
                }
            }
            if (ok) {
                // s = s.substr(0, q + 1) + sign + s.substr(z)
                Str t = STR_INIT;
                str_append_n(&t, s.ptr, q + 1);
                if (minus) str_push(&t, '-');
                str_append_n(&t, s.ptr + z, s.len - z);
                str_free(&s);
                s = t;
            }
        }
    }
    // Remove unnecessary scientific notation (1e0).
    {
        size_t p;
        const size_t q = num_head_end(&s, &p);
        if (q > p && q < s.len && s.ptr[q] == 'e') {
            size_t r = q + 1;
            if (r < s.len && (s.ptr[r] == '+' || s.ptr[r] == '-')) r++;
            size_t z = r;
            while (z < s.len && s.ptr[z] == '0') z++;
            if (z > r && z == s.len) str_truncate(&s, q);
        }
    }
    // Make sure numbers always start with a digit.
    if (s.len && s.ptr[0] == '.') {
        str_insert(&s, 0, SV_LIT("0"));
    } else if (s.len >= 2 && (s.ptr[0] == '+' || s.ptr[0] == '-') && s.ptr[1] == '.') {
        str_insert(&s, 1, SV_LIT("0"));
    }
    // Remove extraneous trailing decimal zeroes.
    {
        const size_t dot = sv_find_char(str_view(&s), '.', 0);
        if (dot != SV_NPOS) {
            size_t e = dot + 1;
            while (num_is_digit(&s, e)) e++;
            const size_t run = e - dot - 1;
            if (run >= 2 && (e == s.len || s.ptr[e] == 'e')) {
                size_t zeros = 0;
                while (zeros < run && s.ptr[e - 1 - zeros] == '0') zeros++;
                const size_t keep = run - zeros > 1 ? run - zeros : 1;
                if (keep < run) str_erase(&s, dot + 1 + keep, run - keep);
            }
        }
    }
    // Remove trailing dot.
    {
        const size_t dot = sv_find_char(str_view(&s), '.', 0);
        if (dot != SV_NPOS && (dot + 1 == s.len || s.ptr[dot + 1] == 'e')) str_erase(&s, dot, 1);
    }
    const StrView out = jsf_strdup(pr, str_view(&s));
    str_free(&s);
    return out;
}

// ---------------------------------------------------------------- text helpers

int jsf_CharAt(const JsfPrinter *pr, int64_t i) {
    return i >= 0 && i < (int64_t)pr->text.len ? (unsigned char)pr->text.ptr[(size_t)i] : -1;
}

int64_t jsf_SkipSpaces(const JsfPrinter *pr, int64_t i, bool backwards) {
    if (i == JSF_NO_INDEX) return JSF_NO_INDEX;
    const int64_t len = (int64_t)pr->text.len;
    int64_t cursor = i;
    while (cursor >= 0 && cursor < len) {
        const char c = pr->text.ptr[(size_t)cursor];
        if (c != ' ' && c != '\t') return cursor;
        cursor += backwards ? -1 : 1;
    }
    if (cursor == -1 || cursor == len) return cursor;
    return JSF_NO_INDEX;
}

int64_t jsf_SkipToLineEnd(const JsfPrinter *pr, int64_t i) {
    if (i == JSF_NO_INDEX) return JSF_NO_INDEX;
    const int64_t len = (int64_t)pr->text.len;
    int64_t cursor = i;
    while (cursor >= 0 && cursor < len) {
        const char c = pr->text.ptr[(size_t)cursor];
        if (c != ',' && c != ';' && c != ' ' && c != '\t') return cursor;
        cursor++;
    }
    if (cursor == -1 || cursor == len) return cursor;
    return JSF_NO_INDEX;
}

int64_t jsf_SkipEverythingButNewLine(const JsfPrinter *pr, int64_t i) {
    if (i == JSF_NO_INDEX) return JSF_NO_INDEX;
    const int64_t len = (int64_t)pr->text.len;
    int64_t cursor = i;
    while (cursor >= 0 && cursor < len) {
        const char c = pr->text.ptr[(size_t)cursor];
        if (c == '\n' || c == '\r') return cursor;
        cursor++;
    }
    if (cursor == -1 || cursor == len) return cursor;
    return JSF_NO_INDEX;
}

int64_t jsf_SkipNewline(const JsfPrinter *pr, int64_t i, bool backwards) {
    if (i == JSF_NO_INDEX) return JSF_NO_INDEX;
    const int c = jsf_CharAt(pr, i);
    if (backwards) {
        if (jsf_CharAt(pr, i - 1) == '\r' && c == '\n') return i - 2;
        if (c == '\n' || c == '\r') return i - 1;
        if ((c == 0xA8 || c == 0xA9) && jsf_CharAt(pr, i - 1) == 0x80 && jsf_CharAt(pr, i - 2) == 0xE2) return i - 3;
    } else {
        if (c == '\r' && jsf_CharAt(pr, i + 1) == '\n') return i + 2;
        if (c == '\n' || c == '\r') return i + 1;
        if (c == 0xE2 && jsf_CharAt(pr, i + 1) == 0x80 && (jsf_CharAt(pr, i + 2) == 0xA8 || jsf_CharAt(pr, i + 2) == 0xA9)) {
            return i + 3;
        }
    }
    return i;
}

int64_t jsf_SkipInlineComment(const JsfPrinter *pr, int64_t i) {
    if (i == JSF_NO_INDEX) return JSF_NO_INDEX;
    if (jsf_CharAt(pr, i) == '/' && jsf_CharAt(pr, i + 1) == '*') {
        const size_t close = sv_find(pr->text, SV_LIT("*/"), (size_t)(i + 2));
        if (close != SV_NPOS) return (int64_t)close + 2;
    }
    return i;
}

int64_t jsf_SkipTrailingComment(const JsfPrinter *pr, int64_t i) {
    if (i == JSF_NO_INDEX) return JSF_NO_INDEX;
    if (jsf_CharAt(pr, i) == '/' && jsf_CharAt(pr, i + 1) == '/') return jsf_SkipEverythingButNewLine(pr, i);
    return i;
}

bool jsf_HasNewline(const JsfPrinter *pr, int64_t i, bool backwards) {
    const int64_t idx = jsf_SkipSpaces(pr, backwards ? i - 1 : i, backwards);
    const int64_t idx2 = jsf_SkipNewline(pr, idx, backwards);
    return idx != idx2;
}

bool jsf_HasNewlineInRange(const JsfPrinter *pr, int64_t start, int64_t end) {
    for (int64_t i = start > 0 ? start : 0; i < end && i < (int64_t)pr->text.len; ++i) {
        if (pr->text.ptr[(size_t)i] == '\n') return true;
    }
    return false;
}

bool jsf_IsNextLineEmptyAfterIndex(const JsfPrinter *pr, int64_t i) {
    int64_t old_idx = 0;
    int64_t idx = i;
    bool first = true;
    while (first || idx != old_idx) {
        first = false;
        old_idx = idx;
        idx = jsf_SkipToLineEnd(pr, idx);
        idx = jsf_SkipInlineComment(pr, idx);
        idx = jsf_SkipSpaces(pr, idx, false);
    }
    idx = jsf_SkipTrailingComment(pr, idx);
    idx = jsf_SkipNewline(pr, idx, false);
    return idx != JSF_NO_INDEX && jsf_HasNewline(pr, idx, false);
}

bool jsf_IsNextLineEmpty(const JsfPrinter *pr, const JsNode *n) { return jsf_IsNextLineEmptyAfterIndex(pr, n->end); }

bool jsf_IsPreviousLineEmpty(const JsfPrinter *pr, int64_t start) {
    int64_t idx = start - 1;
    idx = jsf_SkipSpaces(pr, idx, true);
    idx = jsf_SkipNewline(pr, idx, true);
    idx = jsf_SkipSpaces(pr, idx, true);
    const int64_t idx2 = jsf_SkipNewline(pr, idx, true);
    return idx != idx2;
}

int64_t jsf_GetNextNonSpaceNonCommentCharacterIndex(const JsfPrinter *pr, int64_t i) {
    int64_t old_idx = 0;
    int64_t next = i;
    bool first = true;
    while (first || next != old_idx) {
        first = false;
        old_idx = next;
        next = jsf_SkipSpaces(pr, next, false);
        next = jsf_SkipInlineComment(pr, next);
        next = jsf_SkipTrailingComment(pr, next);
        next = jsf_SkipNewline(pr, next, false);
    }
    return next;
}

int jsf_GetNextNonSpaceNonCommentCharacter(const JsfPrinter *pr, int64_t i) {
    return jsf_CharAt(pr, jsf_GetNextNonSpaceNonCommentCharacterIndex(pr, i));
}

StrView jsf_GetTextWithoutComments(JsfPrinter *pr, uint32_t start, uint32_t end) {
    // (The C++ text_.substr(start, end - start) threw std::out_of_range for
    // start > text size; sv_sub clamps instead.)
    const StrView src = sv_sub(pr->text, start, (size_t)(uint32_t)(end - start));
    char *text = (char *)arena_alloc(&pr->a->mem, src.len + 1);
    if (src.len) memcpy(text, src.ptr, src.len);
    text[src.len] = '\0';
    for (size_t i = 0; i < pr->all_comments.len; i++) {
        const JsfComment *c = pr->all_comments.items[i];
        if (c->start > end) break;
        if (c->end < start) continue;
        for (uint32_t k = c->start; k < c->end; k++) {
            if (k >= start && k < end && k - start < src.len) text[k - start] = ' ';
        }
    }
    return sv_make(text, src.len);
}

bool jsf_IsLineAfterElementEmpty(const JsfPrinter *pr, const JsNode *n) {
    int64_t cur = n->end;
    const int64_t len = (int64_t)pr->text.len;
    while (cur >= 0 && cur < len && pr->text.ptr[(size_t)cur] != ',') {
        cur = jsf_SkipInlineComment(pr, jsf_SkipTrailingComment(pr, cur + 1));
        if (cur == JSF_NO_INDEX) return false;
    }
    return jsf_IsNextLineEmptyAfterIndex(pr, cur);
}

// ---------------------------------------------------------------- AstPath

static const JsfFrame *top_frame(const JsfPrinter *pr) { return &pr->stack.items[pr->stack.len - 1]; }

JsNode *jsf_node(const JsfPrinter *pr) { return top_frame(pr)->node; }

JsNode *jsf_parent(const JsfPrinter *pr) {
    return pr->stack.len >= 2 ? pr->stack.items[pr->stack.len - 2].node : NULL;
}

JsNode *jsf_grandparent(const JsfPrinter *pr) {
    return pr->stack.len >= 3 ? pr->stack.items[pr->stack.len - 3].node : NULL;
}

JsNode *jsf_GetParentNode(const JsfPrinter *pr, size_t count) {
    return pr->stack.len >= count + 2 ? pr->stack.items[pr->stack.len - 2 - count].node : NULL;
}

JsfKey jsf_key(const JsfPrinter *pr) { return (JsfKey)top_frame(pr)->key; }

int jsf_index(const JsfPrinter *pr) { return top_frame(pr)->index; }

bool jsf_IsRoot(const JsfPrinter *pr) { return pr->stack.len == 1; }

bool jsf_IsLast(const JsfPrinter *pr) {
    const JsfFrame *f = top_frame(pr);
    return f->list && f->index == (int)f->list->count - 1;
}

JsNode *jsf_Next(const JsfPrinter *pr) {
    const JsfFrame *f = top_frame(pr);
    return f->list && f->index + 1 < (int)f->list->count ? f->list->items[(size_t)f->index + 1] : NULL;
}

static void push_frame(JsfPrinter *pr, JsNode *node, JsfKey k, int index, const JsNodeList *list) {
    JsfFrame f;
    f.node = node;
    f.key = (uint8_t)k;
    f.index = index;
    f.list = list;
    array_push(&pr->stack, f);
}

void jsf_push(JsfPrinter *pr, JsfKey k) { push_frame(pr, jsf_Child(jsf_node(pr), k), k, -1, NULL); }

void jsf_push_at(JsfPrinter *pr, JsfKey k, int i) {
    const JsNodeList *list = jsf_ListOf(jsf_node(pr), k);
    push_frame(pr, list->items[(size_t)i], k, i, list);
}

void jsf_pop(JsfPrinter *pr) { pr->stack.len--; }

bool jsf_Match(const JsfPrinter *pr, const JsfPathPredFn *preds, size_t n) {
    size_t depth = 0;
    for (size_t i = 0; i < n; i++) {
        const JsfPathPredFn *p = &preds[i];
        if (depth >= pr->stack.len) return false;
        const JsfFrame *f = &pr->stack.items[pr->stack.len - 1 - depth];
        const JsfKey child_key = depth == 0 ? K_None : (JsfKey)pr->stack.items[pr->stack.len - depth].key;
        if (p->fn && !p->fn(f->node, child_key, p->ctx)) return false;
        depth++;
    }
    return true;
}

JsNode *jsf_FindAncestor(const JsfPrinter *pr, JsfNodePred pred, void *ctx) {
    for (size_t i = pr->stack.len - 1; i-- > 0;) {
        if (pr->stack.items[i].node && pred(pr->stack.items[i].node, ctx)) return pr->stack.items[i].node;
    }
    return NULL;
}

// ---------------------------------------------------------------- comments queries

JsfComments *jsf_CommentsOf(JsfPrinter *pr, const JsNode *n) {
    if (!n) return NULL;
    JsfComments **cs = (JsfComments **)intmap_get(&pr->comments_of, node_key(n));
    return cs ? *cs : NULL;
}

bool jsf_Parenthesized(const JsfPrinter *pr, const JsNode *n) { return intmap_has(&pr->parenthesized, node_key(n)); }

void jsf_SetParenthesized(JsfPrinter *pr, const JsNode *n) {
    *(bool *)intmap_put(&pr->parenthesized, node_key(n), NULL) = true;
}

static bool CommentTest(const JsfComment *c, size_t index, size_t count, uint32_t flags, JsfCommentPred fn,
                        void *ctx) {
    if ((flags & JSF_C_LEADING) && !c->leading) return false;
    if ((flags & JSF_C_TRAILING) && !c->trailing) return false;
    if ((flags & JSF_C_DANGLING) && (c->leading || c->trailing)) return false;
    if ((flags & JSF_C_BLOCK) && !jsf_IsBlockComment(c)) return false;
    if ((flags & JSF_C_LINE) && !jsf_IsLineComment(c)) return false;
    if ((flags & JSF_C_FIRST) && index != 0) return false;
    if ((flags & JSF_C_LAST) && index != count - 1) return false;
    if ((flags & JSF_C_PRETTIER_IGNORE) && !jsf_IsPrettierIgnoreComment(c)) return false;
    if (fn && !fn((JsfComment *)c, ctx)) return false;
    return true;
}

bool jsf_HasComment(JsfPrinter *pr, const JsNode *n, uint32_t flags, JsfCommentPred fn, void *ctx) {
    const JsfComments *cs = jsf_CommentsOf(pr, n);
    if (!cs || cs->len == 0) return false;
    if (!flags && !fn) return true;
    for (size_t i = 0; i < cs->len; i++) {
        if (CommentTest(cs->items[i], i, cs->len, flags, fn, ctx)) return true;
    }
    return false;
}

JsfComments jsf_GetComments(JsfPrinter *pr, const JsNode *n, uint32_t flags, JsfCommentPred fn, void *ctx) {
    JsfComments out = {NULL, 0, 0};
    const JsfComments *cs = jsf_CommentsOf(pr, n);
    if (!cs) return out;
    for (size_t i = 0; i < cs->len; i++) {
        if ((!flags && !fn) || CommentTest(cs->items[i], i, cs->len, flags, fn, ctx)) {
            jsf_comments_push_tmp(pr, &out, cs->items[i]);
        }
    }
    return out;
}

bool jsf_HasNodeIgnoreComment(JsfPrinter *pr, const JsNode *n) {
    return n && (intmap_has(&pr->prettier_ignore, node_key(n)) || jsf_HasComment(pr, n, JSF_C_PRETTIER_IGNORE, NULL, NULL));
}

static bool comment_end_has_newline(JsfComment *c, void *ctx) {
    return jsf_HasNewline((const JsfPrinter *)ctx, c->end, false);
}

bool jsf_HasLeadingOwnLineComment(JsfPrinter *pr, const JsNode *n) {
    if (jsf_IsJsxElement(n)) return jsf_HasNodeIgnoreComment(pr, n);
    return jsf_HasComment(pr, n, JSF_C_LEADING, comment_end_has_newline, pr);
}

bool jsf_NeedsHardlineAfterDanglingComment(JsfPrinter *pr, const JsNode *n) {
    if (!jsf_HasComment(pr, n, 0, NULL, NULL)) return false;
    // GetComments(n, kCDangling).back(), without building the list
    const JsfComments *cs = jsf_CommentsOf(pr, n);
    const JsfComment *last = NULL;
    for (size_t i = 0; i < cs->len; i++) {
        if (CommentTest(cs->items[i], i, cs->len, JSF_C_DANGLING, NULL, NULL)) last = cs->items[i];
    }
    return last && !jsf_IsBlockComment(last);
}

bool jsf_IsMeaningfulJsxText(const JsNode *n) {
    if (!jsf_Is(n, JSN_JSXText)) return false;
    const StrView raw = jsf_Raw(n);
    bool has_non_ws = false;
    for (size_t i = 0; i < raw.len; i++) {
        const char c = raw.ptr[i];
        if (c != ' ' && c != '\n' && c != '\r' && c != '\t') {
            has_non_ws = true;
            break;
        }
    }
    return has_non_ws || sv_find_char(raw, '\n', 0) == SV_NPOS;
}

bool jsf_HasJsxIgnoreComment(JsfPrinter *pr) {
    JsNode *n = jsf_node(pr);
    JsNode *p = jsf_parent(pr);
    if (!jsf_IsJsxElement(n) || !jsf_IsJsxElement(p)) return false;
    const JsfFrame *f = top_frame(pr);
    if (!f->list) return false;
    JsNode *prev = NULL;
    for (int i = f->index; i > 0; i--) {
        JsNode *candidate = f->list->items[(size_t)i - 1];
        if (jsf_Is(candidate, JSN_JSXText) && !jsf_IsMeaningfulJsxText(candidate)) continue;
        prev = candidate;
        break;
    }
    return jsf_Is(prev, JSN_JSXExpressionContainer) && jsf_Is(jn_expression(prev), JSN_JSXEmptyExpression) &&
           jsf_HasNodeIgnoreComment(pr, jn_expression(prev));
}

bool jsf_IsIgnored(JsfPrinter *pr) { return jsf_HasNodeIgnoreComment(pr, jsf_node(pr)) || jsf_HasJsxIgnoreComment(pr); }

bool jsf_WillPrintOwnComments(JsfPrinter *pr) {
    JsNode *n = jsf_node(pr);
    JsNode *p = jsf_parent(pr);
    return (jsf_IsJsxElement(n) ||
            (p && (p->type == JSN_JSXSpreadAttribute || p->type == JSN_JSXSpreadChild || jsf_IsUnionType(p) ||
                   ((p->type == JSN_ClassDeclaration || p->type == JSN_ClassExpression) && jn_superClass(p) == n)))) &&
           (!jsf_HasNodeIgnoreComment(pr, n) || (p && jsf_IsUnionType(p)));
}

// ---------------------------------------------------------------- utils/index.js

bool jsf_IsCallExpression(const JsNode *n) {
    if (jsf_Is(n, JSN_ChainExpression)) n = jn_expression(n);
    return jsf_Is(n, JSN_CallExpression);
}

bool jsf_IsMemberExpression(const JsNode *n) {
    if (jsf_Is(n, JSN_ChainExpression)) n = jn_expression(n);
    return jsf_Is(n, JSN_MemberExpression);
}

bool jsf_IsMemberish(const JsNode *n) { return jsf_IsMemberExpression(n); }

bool jsf_IsCallLikeExpression(const JsNode *n) {
    return jsf_IsCallExpression(n) || jsf_Is(n, JSN_NewExpression) || jsf_Is(n, JSN_ImportExpression);
}

// getCallArguments without building a list: the count, and argument i.
static const JsNode *call_args_owner(const JsNode *n) {
    while (jsf_Is(n, JSN_ChainExpression)) n = jn_expression(n);
    return n;
}

static size_t call_arg_count(const JsNode *n) {
    n = call_args_owner(n);
    if (jsf_Is(n, JSN_ImportExpression) || jsf_Is(n, JSN_TSImportType)) return jn_options(n) ? 2 : 1;
    return jn_arguments(n).count;
}

static JsNode *call_arg(const JsNode *n, size_t i) {
    n = call_args_owner(n);
    if (jsf_Is(n, JSN_ImportExpression) || jsf_Is(n, JSN_TSImportType)) return i == 0 ? jn_source(n) : jn_options(n);
    return jn_arguments(n).items[i];
}

JsfNodes jsf_GetCallArguments(JsfPrinter *pr, const JsNode *n) {
    JsfNodes args = {NULL, 0, 0};
    const size_t count = call_arg_count(n);
    for (size_t i = 0; i < count; i++) jsf_nodes_push(pr, &args, call_arg(n, i));
    return args;
}

void jsf_IterateCallArgumentsPath(JsfPrinter *pr, JsfIndexFn fn, void *ctx) {
    JsNode *n = jsf_node(pr);
    if (n->type == JSN_ChainExpression) {
        jsf_push(pr, K_expression);
        jsf_IterateCallArgumentsPath(pr, fn, ctx);
        jsf_pop(pr);
        return;
    }
    if (n->type == JSN_ImportExpression || n->type == JSN_TSImportType) {
        jsf_push(pr, K_source);
        fn(pr, 0, ctx);
        jsf_pop(pr);
        if (pr->bailout || pr->abort) return;  // the C++ exception left the loop here
        if (jn_options(n)) {
            jsf_push(pr, K_options);
            fn(pr, 1, ctx);
            jsf_pop(pr);
        }
    } else {
        const JsNodeList *list = jsf_ListOf(n, K_arguments);
        if (!list) return;
        for (uint32_t i = 0; i < list->count; i++) {
            push_frame(pr, list->items[i], K_arguments, (int)i, list);
            fn(pr, (int)i, ctx);
            jsf_pop(pr);
            if (pr->bailout || pr->abort) return;
        }
    }
}

JsfDoc *jsf_PrintCallArgument(JsfPrinter *pr, int index, const JsfArgs *a) {
    if (pr->abort) return NULL;
    JsNode *n = jsf_node(pr);
    JsfDoc *d;
    if (n->type == JSN_ChainExpression) {
        jsf_push(pr, K_expression);
        d = jsf_PrintCallArgument(pr, index, a);
        jsf_pop(pr);
        return d;
    }
    if (n->type == JSN_ImportExpression || n->type == JSN_TSImportType) {
        const bool has_opts = jn_options(n) != NULL;
        const JsfKey k = (index == 0 || index == (has_opts ? -2 : -1)) ? K_source : K_options;
        jsf_push(pr, k);
        d = jsf_MainPrint(pr, a);
        jsf_pop(pr);
        return d;
    }
    if (index < 0) index += (int)jn_arguments(n).count;
    jsf_push_at(pr, K_arguments, index);
    d = jsf_MainPrint(pr, a);
    jsf_pop(pr);
    return d;
}

JsfNodes jsf_GetFunctionParameters(JsfPrinter *pr, const JsNode *n) {
    JsfNodes ps = {NULL, 0, 0};
    for (uint32_t i = 0; i < jn_params(n).count; i++) jsf_nodes_push(pr, &ps, jn_params(n).items[i]);
    return ps;
}

bool jsf_HasRestParameter(const JsNode *n) {
    const JsNodeList *ps = &jn_params(n);
    return ps->count != 0 && jsf_Is(ps->items[ps->count - 1], JSN_RestElement);
}

bool jsf_IsSimpleCallArgument(JsfPrinter *pr, const JsNode *n, int depth) {
    if (depth <= 0 || !n) return false;
    if (n->type == JSN_ChainExpression || n->type == JSN_TSNonNullExpression) {
        return jsf_IsSimpleCallArgument(pr, jn_expression(n), depth);
    }
    if (jsf_IsRegExpLiteral(n)) return jdoc_string_width(n->str2) <= 5;
    if (jsf_IsLiteral(n) || n->type == JSN_Identifier || n->type == JSN_ThisExpression || n->type == JSN_Super ||
        n->type == JSN_PrivateIdentifier) {
        return true;
    }
    if (n->type == JSN_TemplateLiteral) {
        for (uint32_t i = 0; i < jn_quasis(n).count; i++) {
            if (sv_find_char(jsf_Raw(jn_quasis(n).items[i]), '\n', 0) != SV_NPOS) return false;
        }
        for (uint32_t i = 0; i < jn_expressions(n).count; i++) {
            if (!jsf_IsSimpleCallArgument(pr, jn_expressions(n).items[i], depth - 1)) return false;
        }
        return true;
    }
    if (n->type == JSN_ObjectExpression) {
        for (uint32_t i = 0; i < jn_properties(n).count; i++) {
            const JsNode *p = jn_properties(n).items[i];
            if (p->type != JSN_Property) return false;  // SpreadElement: no shorthand, no value
            if (jn_has(p, JS_FLAG_COMPUTED)) return false;
            if (!(jn_has(p, JS_FLAG_SHORTHAND) || (jn_value(p) && jsf_IsSimpleCallArgument(pr, jn_value(p), depth - 1)))) {
                return false;
            }
        }
        return true;
    }
    if (n->type == JSN_ArrayExpression) {
        for (uint32_t i = 0; i < jn_elements(n).count; i++) {
            const JsNode *e = jn_elements(n).items[i];
            if (e && !jsf_IsSimpleCallArgument(pr, e, depth - 1)) return false;
        }
        return true;
    }
    if (jsf_IsCallLikeExpression(n)) {
        if (n->type == JSN_ImportExpression || jsf_IsSimpleCallArgument(pr, jn_callee(n), depth)) {
            const size_t count = call_arg_count(n);
            if ((int)count > depth) return false;
            for (size_t i = 0; i < count; i++) {
                if (!jsf_IsSimpleCallArgument(pr, call_arg(n, i), depth - 1)) return false;
            }
            return true;
        }
        return false;
    }
    if (jsf_IsMemberExpression(n)) {
        return jsf_IsSimpleCallArgument(pr, jn_object(n), depth) && jsf_IsSimpleCallArgument(pr, jn_property(n), depth);
    }
    if ((n->type == JSN_UnaryExpression &&
         (eq(n->op, "!") || eq(n->op, "-") || eq(n->op, "+") || eq(n->op, "~"))) ||
        n->type == JSN_UpdateExpression) {
        return jsf_IsSimpleCallArgument(pr, jn_argument(n), depth);
    }
    return false;
}

bool jsf_IsLoneShortArgument(JsfPrinter *pr, const JsNode *n) {
    if (jsf_HasComment(pr, n, 0, NULL, NULL)) return false;
    const double threshold = (double)pr->opts->width * 0.25;
#define LE(len) ((double)(len) <= threshold)
    if (n->type == JSN_ThisExpression || (n->type == JSN_Identifier && LE(jdoc_utf16_length(n->str))) ||
        (jsf_IsSignedNumericLiteral(n) && !jsf_HasComment(pr, jn_argument(n), 0, NULL, NULL))) {
        return true;
    }
    if (jsf_IsRegExpLiteral(n)) return LE(jdoc_utf16_length(n->str2));
    if (jsf_IsStringLiteral(n)) return LE(jdoc_utf16_length(jsf_PrintString(pr, jsf_Raw(n))));
    if (n->type == JSN_TemplateLiteral) {
        const StrView raw = jsf_Raw(jn_quasis(n).items[0]);
        return jn_expressions(n).count == 0 && LE(jdoc_utf16_length(raw)) && sv_find_char(raw, '\n', 0) == SV_NPOS;
    }
#undef LE
    if (n->type == JSN_UnaryExpression) return jsf_IsLoneShortArgument(pr, jn_argument(n));
    if (n->type == JSN_CallExpression && jn_arguments(n).count == 0 && jsf_Is(jn_callee(n), JSN_Identifier)) {
        return (double)jdoc_utf16_length(jn_callee(n)->str) <= threshold - 2;
    }
    return jsf_IsLiteral(n);
}

static bool IsNodeMatchesPath(const JsNode *n, const char *path) {
    StrView names[8];
    size_t count = 0;
    const StrView p = sv_from_cstr(path);
    size_t start = 0;
    while (true) {
        const size_t dot = sv_find_char(p, '.', start);
        names[count++] = sv_sub(p, start, dot == SV_NPOS ? SV_NPOS : dot - start);
        if (dot == SV_NPOS) break;
        start = dot + 1;
    }
    for (size_t index = count; index-- > 0;) {
        if (index == 0) return jsf_Is(n, JSN_Identifier) && sv_eq(n->str, names[0]);
        if (!jsf_Is(n, JSN_MemberExpression) || jn_has(n, JS_FLAG_OPTIONAL) || jn_has(n, JS_FLAG_COMPUTED) ||
            !jsf_Is(jn_property(n), JSN_Identifier) || !sv_eq(jn_property(n)->str, names[index])) {
            return false;
        }
        n = jn_object(n);
    }
    return false;
}

static bool IsTestCallCallee(const JsNode *n) {
    static const char *const kPatterns[] = {
        "it",          "it.only",       "it.skip",          "describe",    "describe.only",
        "describe.skip", "test",        "test.only",        "test.skip",   "test.step",
        "test.describe", "test.describe.only", "test.describe.parallel", "test.describe.parallel.only",
        "test.describe.serial", "test.describe.serial.only", "skip", "xit", "xdescribe", "xtest", "fit",
        "fdescribe",   "ftest",
    };
    for (size_t i = 0; i < sizeof kPatterns / sizeof kPatterns[0]; i++) {
        if (IsNodeMatchesPath(n, kPatterns[i])) return true;
    }
    return false;
}

static bool IsAngularTestWrapper(const JsNode *n) {
    if (!jsf_Is(n, JSN_CallExpression) || !jsf_Is(jn_callee(n), JSN_Identifier)) return false;
    const StrView name = jn_callee(n)->str;
    return eq(name, "async") || eq(name, "inject") || eq(name, "fakeAsync") || eq(name, "waitForAsync");
}

static bool IsUnitTestSetupIdentifier(const JsNode *n) {
    return jsf_Is(n, JSN_Identifier) &&
           (eq(n->str, "beforeEach") || eq(n->str, "beforeAll") || eq(n->str, "afterEach") || eq(n->str, "afterAll"));
}

bool jsf_IsTestCall(JsfPrinter *pr, const JsNode *n, const JsNode *parent_node) {
    if (!jsf_Is(n, JSN_CallExpression) || jn_has(n, JS_FLAG_OPTIONAL)) return false;
    const size_t count = call_arg_count(n);
    if (count == 1) {
        if (IsAngularTestWrapper(n) && parent_node && jsf_IsTestCall(pr, parent_node, NULL)) {
            return jsf_IsFunctionOrArrow(call_arg(n, 0));
        }
        if (IsUnitTestSetupIdentifier(jn_callee(n))) return IsAngularTestWrapper(call_arg(n, 0));
    } else if ((count == 2 || count == 3) &&
               (jsf_Is(call_arg(n, 0), JSN_TemplateLiteral) || jsf_IsStringLiteral(call_arg(n, 0))) &&
               IsTestCallCallee(jn_callee(n))) {
        if (count == 3 && !jsf_IsNumericLiteral(call_arg(n, 2))) return false;
        const JsNode *arg1 = call_arg(n, 1);
        bool fn_ok;
        if (count == 2) {
            fn_ok = jsf_IsFunctionOrArrow(arg1);
        } else {
            const bool with_body = jsf_Is(arg1, JSN_FunctionExpression) ||
                                   (jsf_Is(arg1, JSN_ArrowFunctionExpression) &&
                                    jsf_Is(jn_body(arg1), JSN_BlockStatement));
            fn_ok = with_body && jn_params(arg1).count <= 1;  // GetFunctionParameters(args[1]).size()
        }
        return fn_ok || IsAngularTestWrapper(arg1);
    }
    return false;
}

bool jsf_IsFunctionCompositionArgs(JsfPrinter *pr, const JsfNodes *args) {
    (void)pr;
    if (args->len <= 1) return false;
    int count = 0;
    for (size_t i = 0; i < args->len; i++) {
        const JsNode *arg = args->items[i];
        if (jsf_IsFunctionOrArrow(arg)) {
            count += 1;
            if (count > 1) return true;
        } else if (jsf_IsCallExpression(arg)) {
            const size_t nc = call_arg_count(arg);
            for (size_t k = 0; k < nc; k++) {
                if (jsf_IsFunctionOrArrow(call_arg(arg, k))) return true;
            }
        }
    }
    return false;
}

bool jsf_IsLongCurriedCallExpression(const JsfPrinter *pr) {
    JsNode *n = jsf_node(pr);
    JsNode *p = jsf_parent(pr);
    return jsf_key(pr) == K_callee && jsf_IsCallExpression(n) && jsf_IsCallExpression(p) &&
           jn_arguments(p).count != 0 && jn_arguments(n).count > jn_arguments(p).count;
}

static bool TemplateLiteralHasNewLines(const JsNode *t) {
    for (uint32_t i = 0; i < jn_quasis(t).count; i++) {
        if (sv_find_char(jsf_Raw(jn_quasis(t).items[i]), '\n', 0) != SV_NPOS) return true;
    }
    return false;
}

bool jsf_IsTemplateOnItsOwnLine(const JsfPrinter *pr, const JsNode *n) {
    return ((jsf_Is(n, JSN_TemplateLiteral) && TemplateLiteralHasNewLines(n)) ||
            (jsf_Is(n, JSN_TaggedTemplateExpression) && TemplateLiteralHasNewLines(jn_quasi(n)))) &&
           !jsf_HasNewline(pr, n->start, true);
}

bool jsf_StartsWithNoLookaheadToken(const JsNode *n, JsfNodePred pred, void *ctx) {
    switch ((JsNodeType)n->type) {
        case JSN_BinaryExpression:
        case JSN_LogicalExpression:
        case JSN_AssignmentExpression:
            return jsf_StartsWithNoLookaheadToken(jn_left(n), pred, ctx);
        case JSN_MemberExpression:
            return jsf_StartsWithNoLookaheadToken(jn_object(n), pred, ctx);
        case JSN_TaggedTemplateExpression:
            if (jsf_Is(jn_tag(n), JSN_FunctionExpression)) return false;
            return jsf_StartsWithNoLookaheadToken(jn_tag(n), pred, ctx);
        case JSN_CallExpression:
            if (jsf_Is(jn_callee(n), JSN_FunctionExpression)) return false;
            return jsf_StartsWithNoLookaheadToken(jn_callee(n), pred, ctx);
        case JSN_ConditionalExpression:
            return jsf_StartsWithNoLookaheadToken(jn_test(n), pred, ctx);
        case JSN_UpdateExpression:
            return !jn_has(n, JS_FLAG_PREFIX) && jsf_StartsWithNoLookaheadToken(jn_argument(n), pred, ctx);
        case JSN_SequenceExpression:
            return jsf_StartsWithNoLookaheadToken(jn_expressions(n).items[0], pred, ctx);
        case JSN_ChainExpression:
        case JSN_TSSatisfiesExpression:
        case JSN_TSAsExpression:
        case JSN_TSNonNullExpression:
            return jsf_StartsWithNoLookaheadToken(jn_expression(n), pred, ctx);
        default:
            return pred(n, ctx);
    }
}

bool jsf_HasNakedLeftSide(const JsNode *n) {
    switch ((JsNodeType)n->type) {
        case JSN_AssignmentExpression:
        case JSN_BinaryExpression:
        case JSN_LogicalExpression:
        case JSN_ConditionalExpression:
        case JSN_SequenceExpression:
        case JSN_TaggedTemplateExpression:
        case JSN_ChainExpression:
        case JSN_TSAsExpression:
        case JSN_TSSatisfiesExpression:
        case JSN_TSNonNullExpression:
            return true;
        case JSN_UpdateExpression:
            return !jn_has(n, JS_FLAG_PREFIX);
        default:
            return jsf_IsCallExpression(n) || jsf_IsMemberExpression(n);
    }
}

JsfKey jsf_GetLeftSideKey(const JsNode *n, int *index) {
    *index = -1;
    switch ((JsNodeType)n->type) {
        case JSN_SequenceExpression:
        case JSN_TemplateLiteral:
            *index = 0;
            return K_expressions;
        case JSN_AssignmentExpression:
        case JSN_BinaryExpression:
        case JSN_LogicalExpression:
        case JSN_AssignmentPattern:
            return K_left;
        case JSN_ConditionalExpression:
            return K_test;
        case JSN_MemberExpression:
            return K_object;
        case JSN_CallExpression:
        case JSN_NewExpression:
            return K_callee;
        case JSN_TaggedTemplateExpression:
            return K_tag;
        case JSN_UpdateExpression:
        case JSN_UnaryExpression:
        case JSN_SpreadElement:
        case JSN_AwaitExpression:
        case JSN_YieldExpression:
        case JSN_RestElement:
            return jn_argument(n) ? K_argument : K_None;
        case JSN_ChainExpression:
        case JSN_ExpressionStatement:
        case JSN_JSXExpressionContainer:
        case JSN_TSAsExpression:
        case JSN_TSSatisfiesExpression:
        case JSN_TSNonNullExpression:
        case JSN_TSTypeAssertion:
        case JSN_TSInstantiationExpression:
        case JSN_Decorator:
        case JSN_JSXSpreadChild:
        case JSN_TSExportAssignment:
        case JSN_TSExternalModuleReference:
            return K_expression;
        default:
            return K_None;
    }
}

JsNode *jsf_GetLeftSide(const JsNode *n) {
    // node.expressions?.[0] ?? left ?? test ?? callee ?? object ?? tag ?? argument ?? expression
    switch ((JsNodeType)n->type) {
        case JSN_SequenceExpression:
        case JSN_TemplateLiteral:
            return jn_expressions(n).count == 0 ? NULL : jn_expressions(n).items[0];
        default: {
            int idx;
            const JsfKey k = jsf_GetLeftSideKey(n, &idx);
            return k == K_None ? NULL : jsf_Child(n, k);
        }
    }
}

bool jsf_IsJsxWhitespaceExpression(JsfPrinter *pr, const JsNode *n) {
    return jsf_Is(n, JSN_JSXExpressionContainer) && jsf_IsStringLiteral(jn_expression(n)) &&
           eq(jn_expression(n)->str2, " ") && !jsf_HasComment(pr, jn_expression(n), 0, NULL, NULL);
}

// ---------------------------------------------------------------- needs-parens.js

static bool IsDecoratorMemberExpression(const JsNode *n) {
    if (n->type == JSN_Identifier) return true;
    if (n->type == JSN_MemberExpression) {
        return !jn_has(n, JS_FLAG_COMPUTED) && !jn_has(n, JS_FLAG_OPTIONAL) && jsf_Is(jn_property(n), JSN_Identifier) &&
               IsDecoratorMemberExpression(jn_object(n));
    }
    return false;
}

static bool CanDecoratorExpressionUnparenthesized(const JsNode *n) {
    if (n->type == JSN_ChainExpression) n = jn_expression(n);
    return IsDecoratorMemberExpression(n) ||
           (n->type == JSN_CallExpression && !jn_has(n, JS_FLAG_OPTIONAL) && IsDecoratorMemberExpression(jn_callee(n)));
}

static bool IsStatement(const JsNode *n) {
    switch ((JsNodeType)n->type) {
        case JSN_BlockStatement:
        case JSN_BreakStatement:
        case JSN_ClassBody:
        case JSN_ClassDeclaration:
        case JSN_PropertyDefinition:
        case JSN_ContinueStatement:
        case JSN_DebuggerStatement:
        case JSN_DoWhileStatement:
        case JSN_ExportAllDeclaration:
        case JSN_ExportDefaultDeclaration:
        case JSN_ExportNamedDeclaration:
        case JSN_ExpressionStatement:
        case JSN_ForInStatement:
        case JSN_ForOfStatement:
        case JSN_ForStatement:
        case JSN_FunctionDeclaration:
        case JSN_IfStatement:
        case JSN_ImportDeclaration:
        case JSN_LabeledStatement:
        case JSN_MethodDefinition:
        case JSN_ReturnStatement:
        case JSN_SwitchStatement:
        case JSN_ThrowStatement:
        case JSN_TryStatement:
        case JSN_TSDeclareFunction:
        case JSN_TSEnumDeclaration:
        case JSN_TSImportEqualsDeclaration:
        case JSN_TSInterfaceDeclaration:
        case JSN_TSModuleDeclaration:
        case JSN_TSNamespaceExportDeclaration:
        case JSN_VariableDeclaration:
        case JSN_WhileStatement:
        case JSN_WithStatement:
            return true;
        default:
            return false;
    }
}

bool jsf_IsPathInForStatementInitializer(const JsfPrinter *pr) {
    // walk up from the current node
    for (size_t i = pr->stack.len - 1; i-- > 0;) {
        const JsNode *p = pr->stack.items[i].node;
        const JsNode *child = pr->stack.items[i + 1].node;
        if (jsf_Is(p, JSN_ForStatement) && jn_init(p) == child) return true;
    }
    return false;
}

static bool is_chain_expr(JsNode *n, JsfKey k, void *ctx) {
    (void)ctx;
    return k == K_expression && n->type == JSN_ChainExpression;
}
static bool is_tag(JsNode *n, JsfKey k, void *ctx) {
    (void)ctx;
    return k == K_tag && n->type == JSN_TaggedTemplateExpression;
}
static bool is_non_null_expr(JsNode *n, JsfKey k, void *ctx) {
    (void)ctx;
    return k == K_expression && n->type == JSN_TSNonNullExpression;
}
static bool is_object_or_callee(JsNode *n, JsfKey k, void *ctx) {
    (void)ctx;
    return (k == K_object && n->type == JSN_MemberExpression) || (k == K_callee && n->type == JSN_CallExpression);
}
static bool is_call_or_member(JsNode *n, JsfKey k, void *ctx) {
    (void)k;
    (void)ctx;
    return n->type == JSN_CallExpression || n->type == JSN_MemberExpression;
}
static bool is_non_optional_callee_or_object(JsNode *n, JsfKey k, void *ctx) {
    (void)ctx;
    return (k == K_callee && ((n->type == JSN_CallExpression && !jn_has(n, JS_FLAG_OPTIONAL)) ||
                              n->type == JSN_NewExpression)) ||
           (k == K_object && n->type == JSN_MemberExpression && !jn_has(n, JS_FLAG_OPTIONAL));
}

#define PP(f) ((JsfPathPredFn){(f), NULL})
#define PANY ((JsfPathPredFn){NULL, NULL})
#define MATCH(...)                                                                     \
    jsf_Match(pr, (const JsfPathPredFn[]){__VA_ARGS__},                                \
              sizeof((const JsfPathPredFn[]){__VA_ARGS__}) / sizeof(JsfPathPredFn))

bool jsf_ShouldAddParenthesesToChainElement(const JsfPrinter *pr) {
    if (MATCH(PANY, PP(is_chain_expr), PP(is_tag))) return true;
    // (a?.b)!`` and (a?.b!)`` in TypeScript
    if (MATCH(PANY, PP(is_chain_expr), PP(is_non_null_expr), PP(is_tag))) return true;
    if (MATCH(PANY, PP(is_non_null_expr), PP(is_chain_expr), PP(is_tag))) return true;
    if (MATCH(PP(is_call_or_member), PP(is_chain_expr)) &&
        (MATCH(PANY, PANY, PP(is_non_optional_callee_or_object)) ||
         MATCH(PANY, PANY, PP(is_non_null_expr), PP(is_object_or_callee)))) {
        return true;
    }
    // Babel treats `(a?.b!).c` and `(a?.b)!.c` the same
    if (MATCH(PP(is_call_or_member), PP(is_non_null_expr), PP(is_chain_expr), PP(is_object_or_callee))) return true;
    return false;
}

bool jsf_ShouldWrapFunctionForExportDefault(JsfPrinter *pr) {
    JsNode *n = jsf_node(pr);
    JsNode *p = jsf_parent(pr);
    if (n->type == JSN_FunctionExpression || n->type == JSN_ClassExpression) {
        return p->type == JSN_ExportDefaultDeclaration || !jsf_NeedsParens(pr);
    }
    if (!jsf_HasNakedLeftSide(n) || (p->type != JSN_ExportDefaultDeclaration && jsf_NeedsParens(pr))) return false;
    int idx;
    const JsfKey k = jsf_GetLeftSideKey(n, &idx);
    if (k == K_None) return false;
    if (idx >= 0) {
        jsf_push_at(pr, k, idx);
    } else {
        jsf_push(pr, k);
    }
    const bool r = jsf_ShouldWrapFunctionForExportDefault(pr);
    jsf_pop(pr);
    return r;
}

static bool is_for_of(const JsNode *a, void *ctx) {
    (void)ctx;
    return a->type == JSN_ForOfStatement;
}
static bool is_stmt_or_for(const JsNode *a, void *ctx) {
    (void)ctx;
    return a->type == JSN_ExpressionStatement || a->type == JSN_ForStatement || a->type == JSN_ForInStatement;
}
static bool is_not_binary_cast(const JsNode *a, void *ctx) {
    (void)ctx;
    return !jsf_IsBinaryCastExpression(a);
}
static bool is_expression_statement(const JsNode *a, void *ctx) {
    (void)ctx;
    return a->type == JSN_ExpressionStatement;
}
static bool is_arrow(const JsNode *a, void *ctx) {
    (void)ctx;
    return a->type == JSN_ArrowFunctionExpression;
}
// [&](const Node* lm) { return lm == n; }
static bool is_node(const JsNode *lm, void *ctx) { return lm == (const JsNode *)ctx; }

static bool is_var_decl_in_declarations(JsNode *a, JsfKey kk, void *ctx) {
    (void)ctx;
    return kk == K_declarations && a->type == JSN_VariableDeclaration;
}
static bool is_for_in_left(JsNode *a, JsfKey kk, void *ctx) {
    (void)ctx;
    return kk == K_left && a->type == JSN_ForInStatement;
}
static bool is_for_init_or_update(JsNode *a, JsfKey kk, void *ctx) {
    (void)ctx;
    return (kk == K_init || kk == K_update) && a->type == JSN_ForStatement;
}
static bool is_object_pattern_properties(JsNode *a, JsfKey kk, void *ctx) {
    (void)ctx;
    return kk == K_properties && a->type == JSN_ObjectPattern;
}
static bool is_type_annotation_of_annotation(JsNode *a, JsfKey kk, void *ctx) {
    (void)ctx;
    return kk == K_typeAnnotation && a->type == JSN_TSTypeAnnotation;
}
static bool is_return_type_of_arrow(JsNode *a, JsfKey kk, void *ctx) {
    (void)ctx;
    return kk == K_returnType && a->type == JSN_ArrowFunctionExpression;
}

bool jsf_NeedsParens(JsfPrinter *pr) {
    if (jsf_IsRoot(pr)) return false;
    JsNode *n = jsf_node(pr);
    const JsfKey k = jsf_key(pr);
    JsNode *p = jsf_parent(pr);
    if (!n || !p) return false;

    if (IsStatement(n)) return false;

    if (n->type == JSN_Identifier) {
        if (k == K_left && ((eq(n->str, "async") && !jn_has(p, JS_FLAG_AWAIT)) || eq(n->str, "let")) &&
            p->type == JSN_ForOfStatement) {
            return true;
        }
        if (eq(n->str, "let")) {
            JsNode *for_of = jsf_FindAncestor(pr, is_for_of, NULL);
            JsNode *expression = for_of ? jn_left(for_of) : NULL;
            if (expression && jsf_StartsWithNoLookaheadToken(expression, is_node, n)) return true;
        }
        if (k == K_object && eq(n->str, "let") && p->type == JSN_MemberExpression && jn_has(p, JS_FLAG_COMPUTED) &&
            !jn_has(p, JS_FLAG_OPTIONAL)) {
            JsNode *st = jsf_FindAncestor(pr, is_stmt_or_for, NULL);
            JsNode *expression = !st                                    ? NULL
                                 : st->type == JSN_ExpressionStatement ? jn_expression(st)
                                 : st->type == JSN_ForStatement        ? jn_init(st)
                                                                       : jn_left(st);
            if (expression && jsf_StartsWithNoLookaheadToken(expression, is_node, n)) return true;
        }
        // `(type) satisfies never;` and similar cases
        if (k == K_expression &&
            (eq(n->str, "await") || eq(n->str, "interface") || eq(n->str, "module") || eq(n->str, "using") ||
             eq(n->str, "yield") || eq(n->str, "let") || eq(n->str, "component") || eq(n->str, "hook") ||
             eq(n->str, "type"))) {
            JsNode *anc = jsf_FindAncestor(pr, is_not_binary_cast, NULL);
            if (anc && anc != p && anc->type == JSN_ExpressionStatement) return true;
        }
        return false;
    }

    if (n->type == JSN_ObjectExpression || n->type == JSN_FunctionExpression || n->type == JSN_ClassExpression) {
        JsNode *st = jsf_FindAncestor(pr, is_expression_statement, NULL);
        JsNode *expression = st ? jn_expression(st) : NULL;
        if (expression && jsf_StartsWithNoLookaheadToken(expression, is_node, n)) return true;
    }

    if (n->type == JSN_ObjectExpression) {
        JsNode *arrow = jsf_FindAncestor(pr, is_arrow, NULL);
        JsNode *body = arrow ? jn_body(arrow) : NULL;
        if (body && body->type != JSN_SequenceExpression && body->type != JSN_AssignmentExpression &&
            jsf_StartsWithNoLookaheadToken(body, is_node, n)) {
            return true;
        }
    }

    switch ((JsNodeType)p->type) {
        case JSN_ParenthesizedExpression:
            return false;
        case JSN_ClassDeclaration:
        case JSN_ClassExpression:
            if (k == K_superClass &&
                (n->type == JSN_ArrowFunctionExpression || n->type == JSN_AssignmentExpression ||
                 n->type == JSN_AwaitExpression || n->type == JSN_BinaryExpression ||
                 n->type == JSN_ConditionalExpression || n->type == JSN_LogicalExpression ||
                 n->type == JSN_NewExpression || n->type == JSN_ObjectExpression ||
                 n->type == JSN_SequenceExpression || n->type == JSN_TaggedTemplateExpression ||
                 n->type == JSN_UnaryExpression || n->type == JSN_UpdateExpression ||
                 n->type == JSN_YieldExpression || n->type == JSN_TSNonNullExpression ||
                 (n->type == JSN_ClassExpression && jn_decorators(n).count != 0))) {
                return true;
            }
            break;
        case JSN_ExportDefaultDeclaration:
            return jsf_ShouldWrapFunctionForExportDefault(pr) || n->type == JSN_SequenceExpression;
        case JSN_Decorator:
            if (k == K_expression && !CanDecoratorExpressionUnparenthesized(n)) return true;
            break;
        case JSN_BinaryExpression:
            if (k == K_left && (eq(p->op, "in") || eq(p->op, "instanceof")) && n->type == JSN_UnaryExpression) {
                return true;
            }
            break;
        case JSN_VariableDeclarator:
            if (k == K_init && MATCH(PANY, PANY, PP(is_var_decl_in_declarations), PP(is_for_in_left))) return true;
            break;
        default:
            break;
    }

    switch ((JsNodeType)n->type) {
        case JSN_UpdateExpression:
            if (p->type == JSN_UnaryExpression) {
                return jn_has(n, JS_FLAG_PREFIX) &&
                       ((eq(n->op, "++") && eq(p->op, "+")) || (eq(n->op, "--") && eq(p->op, "-")));
            }
            JSF_FALLTHROUGH;
        case JSN_UnaryExpression:
            switch ((JsNodeType)p->type) {
                case JSN_UnaryExpression:
                    return sv_eq(n->op, p->op) && (eq(n->op, "+") || eq(n->op, "-"));
                case JSN_MemberExpression:
                    return k == K_object;
                case JSN_TaggedTemplateExpression:
                    return true;
                case JSN_NewExpression:
                case JSN_CallExpression:
                    return k == K_callee;
                case JSN_BinaryExpression:
                    return k == K_left && eq(p->op, "**");
                case JSN_TSNonNullExpression:
                    return true;
                default:
                    return false;
            }
        case JSN_BinaryExpression:
            if (p->type == JSN_UpdateExpression) return true;
            if (eq(n->op, "in") && jsf_IsPathInForStatementInitializer(pr)) return true;
            JSF_FALLTHROUGH;
        case JSN_TSTypeAssertion:
        case JSN_TSAsExpression:
        case JSN_TSSatisfiesExpression:
        case JSN_LogicalExpression:
            switch ((JsNodeType)p->type) {
                case JSN_TSAsExpression:
                case JSN_TSSatisfiesExpression:
                    return !jsf_IsBinaryCastExpression(n);
                case JSN_ConditionalExpression:
                    return jsf_IsBinaryCastExpression(n) || (n->type == JSN_LogicalExpression && eq(n->op, "??"));
                case JSN_CallExpression:
                case JSN_NewExpression:
                    return k == K_callee;
                case JSN_ClassExpression:
                case JSN_ClassDeclaration:
                    return k == K_superClass;
                case JSN_TSTypeAssertion:
                case JSN_TaggedTemplateExpression:
                case JSN_UnaryExpression:
                case JSN_JSXSpreadAttribute:
                case JSN_SpreadElement:
                case JSN_AwaitExpression:
                case JSN_TSNonNullExpression:
                case JSN_UpdateExpression:
                    return true;
                case JSN_MemberExpression:
                    return k == K_object;
                case JSN_AssignmentExpression:
                case JSN_AssignmentPattern:
                    return k == K_left && (n->type == JSN_TSTypeAssertion || jsf_IsBinaryCastExpression(n));
                case JSN_LogicalExpression:
                    if (n->type == JSN_LogicalExpression) return !sv_eq(p->op, n->op);
                    JSF_FALLTHROUGH;
                case JSN_BinaryExpression: {
                    const StrView op = n->op;
                    if (n->type == JSN_TSTypeAssertion) return jsf_IsBitwiseOperator(p->op);  // precedence undefined
                    if (op.len == 0) return true;
                    const int prec = jsf_GetPrecedence(op);
                    const StrView pop = p->op;
                    const int pprec = jsf_GetPrecedence(pop);
                    if (pprec > prec) return true;
                    if (k == K_right && pprec == prec) return true;
                    if (pprec == prec && !jsf_ShouldFlatten(pop, op)) return true;
                    if (pprec < prec && eq(op, "%")) return eq(pop, "+") || eq(pop, "-");
                    if (jsf_IsBitwiseOperator(pop)) return true;
                    return false;
                }
                default:
                    return false;
            }
        case JSN_SequenceExpression:
            return p->type != JSN_ForStatement;
        case JSN_YieldExpression:
            if (p->type == JSN_AwaitExpression || p->type == JSN_TSTypeAssertion) return true;
            JSF_FALLTHROUGH;
        case JSN_AwaitExpression:
            switch ((JsNodeType)p->type) {
                case JSN_TaggedTemplateExpression:
                case JSN_UnaryExpression:
                case JSN_LogicalExpression:
                case JSN_SpreadElement:
                case JSN_TSAsExpression:
                case JSN_TSSatisfiesExpression:
                case JSN_TSNonNullExpression:
                    return true;
                case JSN_MemberExpression:
                    return k == K_object;
                case JSN_NewExpression:
                case JSN_CallExpression:
                    return k == K_callee;
                case JSN_ConditionalExpression:
                    return k == K_test;
                case JSN_BinaryExpression:
                    if (!jn_argument(n) && eq(p->op, "|>")) return false;
                    return true;
                default:
                    return false;
            }
        case JSN_Literal:
            if (n->lit == JS_LIT_STRING && p->type == JSN_ExpressionStatement && !jn_has(p, JS_FLAG_HAS_DIRECTIVE)) {
                JsNode *gp = jsf_grandparent(pr);
                return gp && (gp->type == JSN_Program || gp->type == JSN_BlockStatement);
            }
            return k == K_object && jsf_IsMemberExpression(p) && jsf_IsNumericLiteral(n);
        case JSN_AssignmentExpression:
            if ((k == K_init || k == K_update) && p->type == JSN_ForStatement) return false;
            if (k == K_expression && jn_left(n)->type != JSN_ObjectPattern && p->type == JSN_ExpressionStatement) {
                return false;
            }
            if (k == K_key && p->type == JSN_TSPropertySignature) return false;
            if (p->type == JSN_AssignmentExpression) return false;
            if (k == K_expressions && p->type == JSN_SequenceExpression &&
                MATCH(PANY, PANY, PP(is_for_init_or_update))) {
                return false;
            }
            if (k == K_value && p->type == JSN_Property && MATCH(PANY, PANY, PP(is_object_pattern_properties))) {
                return false;
            }
            return true;
        case JSN_ConditionalExpression:
            switch ((JsNodeType)p->type) {
                case JSN_TaggedTemplateExpression:
                case JSN_UnaryExpression:
                case JSN_SpreadElement:
                case JSN_BinaryExpression:
                case JSN_LogicalExpression:
                case JSN_ExportDefaultDeclaration:
                case JSN_AwaitExpression:
                case JSN_JSXSpreadAttribute:
                case JSN_TSTypeAssertion:
                case JSN_TSAsExpression:
                case JSN_TSSatisfiesExpression:
                case JSN_TSNonNullExpression:
                    return true;
                case JSN_NewExpression:
                case JSN_CallExpression:
                    return k == K_callee;
                case JSN_ConditionalExpression:
                    return k == K_test;
                case JSN_MemberExpression:
                    return k == K_object;
                default:
                    return false;
            }
        case JSN_FunctionExpression:
            switch ((JsNodeType)p->type) {
                case JSN_NewExpression:
                case JSN_CallExpression:
                    return k == K_callee;
                case JSN_TaggedTemplateExpression:
                    return true;
                default:
                    return false;
            }
        case JSN_ArrowFunctionExpression:
            switch ((JsNodeType)p->type) {
                case JSN_BinaryExpression:
                    return !eq(p->op, "|>") || jsf_Parenthesized(pr, n);
                case JSN_NewExpression:
                case JSN_CallExpression:
                    return k == K_callee;
                case JSN_MemberExpression:
                    return k == K_object;
                case JSN_TSAsExpression:
                case JSN_TSSatisfiesExpression:
                case JSN_TSNonNullExpression:
                case JSN_TaggedTemplateExpression:
                case JSN_UnaryExpression:
                case JSN_LogicalExpression:
                case JSN_AwaitExpression:
                case JSN_TSTypeAssertion:
                    return true;
                case JSN_ConditionalExpression:
                    return k == K_test;
                default:
                    return false;
            }
        case JSN_ClassExpression:
            return p->type == JSN_NewExpression && k == K_callee;
        case JSN_CallExpression:
        case JSN_MemberExpression:
            if (jsf_ShouldAddParenthesesToChainElement(pr)) return true;
            JSF_FALLTHROUGH;
        case JSN_TaggedTemplateExpression:
        case JSN_TSNonNullExpression:
            if (k == K_callee && p->type == JSN_NewExpression) {
                const JsNode *object = n;
                while (object) {
                    switch ((JsNodeType)object->type) {
                        case JSN_CallExpression:
                            return true;
                        case JSN_MemberExpression:
                            object = jn_object(object);
                            break;
                        case JSN_TaggedTemplateExpression:
                            object = jn_tag(object);
                            break;
                        case JSN_TSNonNullExpression:
                            object = jn_expression(object);
                            break;
                        default:
                            return false;
                    }
                }
            }
            return false;
        case JSN_JSXFragment:
        case JSN_JSXElement:
            return k == K_callee || (k == K_left && p->type == JSN_BinaryExpression && eq(p->op, "<")) ||
                   (!jsf_IsArrayExpression(p) && p->type != JSN_ArrowFunctionExpression &&
                    p->type != JSN_AssignmentExpression && p->type != JSN_AssignmentPattern &&
                    p->type != JSN_BinaryExpression && p->type != JSN_NewExpression &&
                    p->type != JSN_ConditionalExpression && p->type != JSN_ExpressionStatement &&
                    p->type != JSN_JSXAttribute && p->type != JSN_JSXElement &&
                    p->type != JSN_JSXExpressionContainer && p->type != JSN_JSXFragment &&
                    p->type != JSN_LogicalExpression && !jsf_IsCallExpression(p) && !jsf_IsObjectProperty(p) &&
                    p->type != JSN_ReturnStatement && p->type != JSN_ThrowStatement &&
                    p->type != JSN_VariableDeclarator && p->type != JSN_YieldExpression);
        case JSN_TSInstantiationExpression:
            return k == K_object && jsf_IsMemberExpression(p);
        case JSN_TSFunctionType:
            if (MATCH(PANY, PP(is_type_annotation_of_annotation), PP(is_return_type_of_arrow))) return true;
            JSF_FALLTHROUGH;
        case JSN_TSConditionalType:
        case JSN_TSConstructorType:
            if (k == K_extendsType && jsf_IsConditionalType(n) && p->type == n->type) return true;
            if (k == K_checkType && jsf_IsConditionalType(p)) return true;
            if (k == K_extendsType && p->type == JSN_TSConditionalType) {
                const JsNode *ann = jn_returnType(n) ? jn_returnType(n) : jn_typeAnnotation(n);
                const JsNode *t = ann ? jn_typeAnnotation(ann) : NULL;
                if (t && t->type == JSN_TSTypePredicate && jn_typeAnnotation(t)) {
                    t = jn_typeAnnotation(jn_typeAnnotation(t));
                }
                if (t && t->type == JSN_TSInferType && jn_typeParameter(t) && jn_constraint(jn_typeParameter(t))) {
                    return true;
                }
            }
            JSF_FALLTHROUGH;
        case JSN_TSUnionType:
        case JSN_TSIntersectionType:
            if ((jsf_IsUnionType(p) || p->type == JSN_TSIntersectionType) && jn_types(p).count > 1 &&
                (!(n->type == JSN_TSUnionType || n->type == JSN_TSIntersectionType) || jn_types(n).count > 1)) {
                return true;
            }
            JSF_FALLTHROUGH;
        case JSN_TSInferType:
            if (n->type == JSN_TSInferType) {
                if (p->type == JSN_TSRestType) return false;
                if (k == K_types && (p->type == JSN_TSUnionType || p->type == JSN_TSIntersectionType) &&
                    jsf_Is(jn_typeParameter(n), JSN_TSTypeParameter) && jn_constraint(jn_typeParameter(n))) {
                    return true;
                }
            }
            JSF_FALLTHROUGH;
        case JSN_TSTypeOperator:
            return p->type == JSN_TSArrayType || p->type == JSN_TSOptionalType || p->type == JSN_TSRestType ||
                   (k == K_objectType && p->type == JSN_TSIndexedAccessType) || p->type == JSN_TSTypeOperator;
        case JSN_TSTypeQuery:
            return (k == K_objectType && p->type == JSN_TSIndexedAccessType) ||
                   (k == K_elementType && p->type == JSN_TSArrayType);
        default:
            break;
    }
    return false;
}
