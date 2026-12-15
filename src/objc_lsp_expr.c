#include "objc_lsp_expr.h"

#include <ctype.h>
#include <string.h>

static bool one_of(StrView word, const char *const *words, size_t count) {
    for (size_t i = 0; i < count; ++i) {
        if (sv_eq_cstr(word, words[i])) return true;
    }
    return false;
}

// Bytewise-sorted tables keep the hot membership checks logarithmic.
static bool sorted_contains(StrView word, const char *const *words, size_t count) {
    size_t lo = 0;
    while (lo < count) {
        const size_t mid = lo + (count - lo) / 2;
        const int order = sv_cmp(word, sv_from_cstr(words[mid]));
        if (!order) return true;
        if (order < 0) count = mid;
        else lo = mid + 1;
    }
    return false;
}

bool objc_is_reserved(StrView word) {
    static const char *const words[] = {
        "NO", "NULL", "Nil", "YES", "_Atomic", "_Bool", "_Complex", "_Nonnull", "_Null_unspecified",
        "_Nullable", "__attribute", "__attribute__", "__auto_type", "__autoreleasing", "__block", "__bridge",
        "__bridge_retained", "__bridge_transfer", "__contravariant", "__covariant", "__kindof", "__strong",
        "__typeof", "__typeof__", "__unsafe_unretained", "__weak", "auto", "break", "bycopy", "byref", "case",
        "char", "const", "continue", "default", "do", "double", "else", "enum", "extern", "false", "float",
        "for", "goto", "if", "in", "inline", "inout", "int", "long", "nil", "nonnull", "null_unspecified",
        "nullable", "oneway", "out", "register", "restrict", "return", "self", "short", "signed", "sizeof",
        "static", "struct", "super", "switch", "true", "typedef", "typeof", "union", "unsigned", "void",
        "volatile", "while",
    };
    return sorted_contains(word, words, sizeof(words) / sizeof(*words));
}

bool objc_is_qualifier(StrView word) {
    static const char *const words[] = {
        "_Nonnull", "_Null_unspecified", "_Nullable", "_Nullable_result", "__attribute", "__attribute__",
        "__autoreleasing", "__block", "__contravariant", "__covariant", "__kindof", "__nonnull", "__nullable",
        "__strong", "__unsafe_unretained", "__unused", "__weak", "bycopy", "byref", "const", "extern", "in",
        "inline", "inout", "nonnull", "null_unspecified", "nullable", "oneway", "out", "register", "restrict",
        "signed", "static", "unsigned", "volatile",
    };
    return sorted_contains(word, words, sizeof(words) / sizeof(*words));
}

StrView objc_type_name(StrView type) {
    const size_t generic = sv_find_char(type, '<', 0);
    for (size_t i = 0; i < type.len && i != generic;) {
        if (!objc_ident_start((unsigned char)type.ptr[i])) {
            ++i;
            continue;
        }
        size_t end = i + 1;
        while (end < type.len && objc_ident_char((unsigned char)type.ptr[end])) ++end;
        const StrView name = sv_sub(type, i, end - i);
        if (!objc_is_qualifier(name) && !sv_eq_cstr(name, "struct") && !sv_eq_cstr(name, "enum") &&
            !sv_eq_cstr(name, "union")) return name;
        i = end;
    }
    return SV_LIT("");
}

StrView objc_element_type_name(StrView type) {
    const size_t generic = sv_find_char(type, '<', 0);
    return generic == SV_NPOS ? SV_LIT("") : objc_type_name(sv_tail(type, generic + 1));
}

static bool has_token(ObjcExpr expr, int index) {
    return index >= 0 && (size_t)index < expr.lex->significant.len;
}

static const ObjcToken *token_at(ObjcExpr expr, int index) {
    return &expr.lex->tokens.items[expr.lex->significant.items[index]];
}

static StrView token_text(ObjcExpr expr, int index) {
    const ObjcToken *token = token_at(expr, index);
    return sv_sub(expr.source, token->off, token->end_off - token->off);
}

static bool is_token(ObjcExpr expr, int index, const char *text) {
    return has_token(expr, index) && sv_eq_cstr(token_text(expr, index), text);
}

static int partner(ObjcExpr expr, int index) {
    return has_token(expr, index) ? expr.lex->match.items[index] : -1;
}

bool objc_looks_like_type(ObjcExpr expr, int start, int end) {
    if (start >= end || !has_token(expr, start) || (size_t)end > expr.lex->significant.len ||
        token_at(expr, start)->kind != OBJC_TOKEN_IDENT) return false;
    static const char *const primitives[] = {
        "int", "char", "short", "long", "float", "double", "unsigned", "signed", "void", "id", "BOOL",
        "Class", "SEL", "instancetype", "const", "struct", "NSInteger", "NSUInteger", "size_t", "bool",
    };
    bool star = false;
    for (int i = start; i < end; ++i) {
        if (token_at(expr, i)->kind == OBJC_TOKEN_IDENT) continue;
        const StrView text = token_text(expr, i);
        if (text.len != 1 || !text.ptr[0] || !strchr("*<>,^", text.ptr[0])) return false;
        if (text.ptr[0] == '*') star = true;
    }
    const StrView first = token_text(expr, start);
    if (star || one_of(first, primitives, sizeof(primitives) / sizeof(*primitives))) return true;
    // A capitalized single word that is not a known class can be a typedef cast.
    return end == start + 1 && isupper((unsigned char)first.ptr[0]) &&
           (!expr.is_class || !expr.is_class(first, expr.context));
}

static bool primary_start(ObjcExpr expr, int index) {
    if (!has_token(expr, index)) return false;
    const ObjcTokenKind kind = token_at(expr, index)->kind;
    if (kind == OBJC_TOKEN_IDENT || kind == OBJC_TOKEN_STRING || kind == OBJC_TOKEN_NUMBER) return true;
    const StrView text = token_text(expr, index);
    return text.len == 1 && text.ptr[0] && strchr("[(@*&", text.ptr[0]);
}

bool objc_is_message_start(ObjcExpr expr, int index) {
    if (index <= 0) return true;
    const int previous = index - 1;
    const ObjcTokenKind kind = token_at(expr, previous)->kind;
    const StrView text = token_text(expr, previous);
    if (sv_eq_cstr(text, "@")) return false;
    if (kind == OBJC_TOKEN_IDENT) {
        static const char *const words[] = {"return", "case", "in", "else", "do"};
        return one_of(text, words, sizeof(words) / sizeof(*words));
    }
    if (kind == OBJC_TOKEN_STRING || kind == OBJC_TOKEN_NUMBER || sv_eq_cstr(text, "]")) return false;
    if (!sv_eq_cstr(text, ")")) return true;
    const int open = partner(expr, previous);
    if (open > 0) {
        static const char *const control[] = {"if", "while", "for", "switch", "@synchronized"};
        if (one_of(token_text(expr, open - 1), control, sizeof(control) / sizeof(*control))) return true;
    }
    return open >= 0 && objc_looks_like_type(expr, open + 1, previous);
}

int objc_receiver_end(ObjcExpr expr, int start, int limit) {
    if (start >= limit) return start - 1;
    int index = start;
    for (;;) {
        // Skip prefix operators and casts before the primary.
        while (index < limit) {
            const StrView text = token_text(expr, index);
            if (text.len != 1 || !text.ptr[0] || !strchr("*&!-~", text.ptr[0])) break;
            ++index;
        }
        if (index >= limit) return limit - 1;
        if (is_token(expr, index, "(")) {
            const int close = partner(expr, index);
            if (close < 0 || close >= limit) return limit - 1;
            if (close + 1 < limit && primary_start(expr, close + 1) && objc_looks_like_type(expr, index + 1, close)) {
                index = close + 1;
                continue;
            }
            index = close;
        } else if (is_token(expr, index, "[") || is_token(expr, index, "{")) {
            const int close = partner(expr, index);
            if (close < 0 || close >= limit) return limit - 1;
            index = close;
        } else if (is_token(expr, index, "@")) {
            ++index;
            if (index < limit && (is_token(expr, index, "[") || is_token(expr, index, "{") || is_token(expr, index, "("))) {
                const int close = partner(expr, index);
                if (close < 0 || close >= limit) return limit - 1;
                index = close;
            }
        } else if (token_at(expr, index)->kind == OBJC_TOKEN_STRING) {
            while (index + 1 < limit && token_at(expr, index + 1)->kind == OBJC_TOKEN_STRING) ++index;
        }
        break;
    }

    // Postfix member lookup, call, and subscript.
    while (index + 1 < limit) {
        const int next = index + 1;
        if ((is_token(expr, next, ".") || is_token(expr, next, "->")) &&
            next + 1 < limit && token_at(expr, next + 1)->kind == OBJC_TOKEN_IDENT) {
            index = next + 1;
        } else if (is_token(expr, next, "(") ||
                   (is_token(expr, next, "[") && token_at(expr, index)->kind != OBJC_TOKEN_PUNCT)) {
            const int close = partner(expr, next);
            if (close < 0 || close >= limit) break;
            index = close;
        } else {
            break;
        }
    }
    return index;
}

ObjcSelectorParts objc_selector_parts(ObjcExpr expr, int receiver_end, int limit) {
    ObjcSelectorParts parts = ARRAY_INIT;
    int index = receiver_end + 1;
    int questions = 0;
    if (index < limit && token_at(expr, index)->kind == OBJC_TOKEN_IDENT && !is_token(expr, index + 1, ":")) {
        array_push(&parts, index);
        return parts;
    }
    while (index < limit) {
        const ObjcTokenKind kind = token_at(expr, index)->kind;
        const StrView text = token_text(expr, index);
        if (sv_eq_cstr(text, "?")) ++questions;
        if (kind == OBJC_TOKEN_IDENT && index + 1 < limit && is_token(expr, index + 1, ":")) {
            // A colon in a conditional is not part of the selector.
            if (questions > 0 && index != receiver_end + 1) --questions;
            else array_push(&parts, index);
            index += 2;
            continue;
        }
        if (sv_eq_cstr(text, ":")) {
            if (questions > 0) --questions;
            else if (parts.len && (index <= 0 || token_at(expr, index - 1)->kind != OBJC_TOKEN_IDENT))
                array_push(&parts, index);
        }
        if (sv_eq_cstr(text, "(") || sv_eq_cstr(text, "[") || sv_eq_cstr(text, "{")) {
            const int close = partner(expr, index);
            if (close > index && close < limit) {
                index = close + 1;
                continue;
            }
        }
        ++index;
    }
    return parts;
}

int objc_open_bracket_before(ObjcExpr expr, int index, const char *which) {
    int depth = 0;
    for (int i = index - 1, seen = 0; i >= 0 && seen < 4000; --i, ++seen) {
        const ObjcTokenKind kind = token_at(expr, i)->kind;
        if (kind == OBJC_TOKEN_AT_WORD && depth == 0) return -1;
        if (kind != OBJC_TOKEN_PUNCT) continue;
        const StrView text = token_text(expr, i);
        if (text.len != 1 || !text.ptr[0]) continue;
        const char byte = text.ptr[0];
        if (strchr(")]}", byte)) {
            ++depth;
        } else if (strchr("([{", byte)) {
            if (depth == 0) return byte != '{' && strchr(which, byte) ? i : -1;
            --depth;
        } else if (byte == ';' && depth == 0) {
            return -1;
        }
    }
    return -1;
}

StrView objc_expr_token_text(ObjcExpr expr, int index) {
    return has_token(expr, index) ? token_text(expr, index) : SV_LIT("");
}

bool objc_expr_token_is(ObjcExpr expr, int index, const char *word) {
    return is_token(expr, index, word);
}

int objc_expr_partner(ObjcExpr expr, int index) {
    return partner(expr, index);
}

ObjcMessagePosition objc_message_position(ObjcExpr expr, int before) {
    int search = before;
    for (int tries = 0; tries < 8; ++tries) {
        const int open = objc_open_bracket_before(expr, search, "[");
        if (open < 0) break;
        if (objc_is_message_start(expr, open)) {
            const int end = objc_receiver_end(expr, open + 1, before);
            return (ObjcMessagePosition){open, end >= open + 1 && end < before ? end : -1};
        }
        search = open;
    }
    return (ObjcMessagePosition){-1, -1};
}
