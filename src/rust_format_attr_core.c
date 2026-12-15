#include "rust_format_attr_core.h"

#include "uint128.h"

static bool blank_line(StrView text) {
    size_t newline = sv_find_char(text, '\n', 0);
    return newline != SV_NPOS && sv_find_char(text, '\n', newline + 1) != SV_NPOS;
}

RustFormatAttrSpacing rust_format_attr_spacing(StrView gap) {
    size_t comment = sv_find_char(gap, '/', 0);
    if (comment == SV_NPOS) {
        bool blank = blank_line(gap);
        return (RustFormatAttrSpacing){blank, blank};
    }
    StrView trailing = sv_tail(gap, rust_format_trim_end(gap).len);
    return (RustFormatAttrSpacing){blank_line(sv_make(gap.ptr, comment)), blank_line(trailing)};
}

void rust_format_spell_derive(Str* out, StrView prefix, StrView items, StrView inner, StrView outer,
                              size_t inline_width) {
    bool nested = items.len > inline_width || sv_find_char(items, '\n', 0) != SV_NPOS;
    str_append(out, prefix);
    str_append_cstr(out, "[derive(");
    if (nested) {
        str_append(out, inner);
        str_append(out, items);
        str_append(out, outer);
    } else {
        if (items.len && items.ptr[items.len - 1] == ',') --items.len;
        str_append(out, items);
    }
    str_append_cstr(out, ")]");
}

bool rust_format_rewrite_attrs(Str* out, size_t count, bool merge_derives, StrView indent,
                               const RustFormatAttrRewriteOps* ops, void* context) {
    size_t start = 0;
    while (start < count) {
        uint8_t kind = ops->kind(context, start);
        if (!merge_derives && kind == RUST_ATTR_DERIVE) kind = RUST_ATTR_REGULAR;
        size_t end = start + 1;
        if (kind != RUST_ATTR_REGULAR) {
            while (end < count) {
                StrView gap = ops->gap(context, end - 1);
                if (blank_line(gap) || sv_find_char(gap, '/', 0) != SV_NPOS ||
                    ops->kind(context, end) != kind) break;
                ++end;
            }
        }
        if (!ops->rewrite(context, start, end - start, kind, out)) return false;
        start = end;
        if (end == count) break;

        RustFormatAttrSpacing spacing = {false, false};
        if (kind == RUST_ATTR_DOC) spacing = rust_format_attr_spacing(ops->gap(context, end - 1));
        StrView comment;
        if (!ops->recover(context, end - 1, &comment)) return false;
        if (kind != RUST_ATTR_DOC && ops->kind(context, end) == RUST_ATTR_DOC)
            spacing = rust_format_attr_spacing(ops->gap(context, end - 1));
        if (kind == RUST_ATTR_DOC && comment.len && spacing.before) str_push(out, '\n');
        str_append(out, comment);
        str_push(out, '\n');
        if (spacing.after) str_push(out, '\n');
        str_append(out, indent);
    }
    return true;
}

bool rust_format_meta_path(uint32_t* index, uint32_t end, RustFormatMetaTokenAt token,
                           RustFormatMetaSegment segment, void* context) {
    uint32_t start = *index;
    if (start >= end) return false;
    uint8_t first = token(context, start);
    if (first != RUST_TOK_Ident && first != RUST_TOK_PathSep) return false;
    segment(context, start, first == RUST_TOK_PathSep);
    ++*index;
    if (first == RUST_TOK_Ident) {
        if (*index >= end || token(context, *index) != RUST_TOK_PathSep) return true;
        ++*index;
    }
    for (;;) {
        if (*index >= end || token(context, *index) != RUST_TOK_Ident) return false;
        segment(context, (*index)++, false);
        if (*index >= end || token(context, *index) != RUST_TOK_PathSep) return true;
        ++*index;
    }
}

bool rust_format_meta_open(uint8_t token) {
    return token == RUST_TOK_OpenParen || token == RUST_TOK_OpenBrace || token == RUST_TOK_OpenBracket;
}

bool rust_format_meta_close(uint8_t token) {
    return token == RUST_TOK_CloseParen || token == RUST_TOK_CloseBrace || token == RUST_TOK_CloseBracket;
}

static unsigned radix(char c) {
    switch (c) {
    case 'x': return 16;
    case 'o': return 8;
    case 'b': return 2;
    default: return 10;
    }
}

static bool valid_integer(StrView text) {
    size_t first = 0;
    while (first < text.len && text.ptr[first] == '_') ++first;
    if (first == text.len) return false;

    size_t next = first + 1;
    while (next < text.len && text.ptr[next] == '_') ++next;
    unsigned base = text.ptr[first] == '0' && next < text.len ? radix(text.ptr[next]) : 10;

    MepU128 value = {0};
    MepU128 max = mep_u128_limit(128, false);
    bool any = false;
    for (size_t i = base == 10 ? first : next + 1; i < text.len; ++i) {
        char c = text.ptr[i];
        if (c == '_') continue;
        unsigned digit;
        if (c >= '0' && c <= '9') digit = (unsigned)(c - '0');
        else if (c >= 'a' && c <= 'f') digit = (unsigned)(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') digit = (unsigned)(c - 'A' + 10);
        else return false;
        if (digit >= base || !mep_u128_append(&value, base, digit, max)) return false;
        any = true;
    }
    return any;
}

static bool float_suffix(StrView suffix) {
    return !suffix.len || sv_eq_cstr(suffix, "f16") || sv_eq_cstr(suffix, "f32") ||
           sv_eq_cstr(suffix, "f64") || sv_eq_cstr(suffix, "f128");
}

bool rust_format_meta_literal(uint8_t kind, StrView symbol, StrView suffix) {
    if (kind == RUST_LIT_Float) return float_suffix(suffix);
    if (kind != RUST_LIT_Integer) return !suffix.len || kind == RUST_LIT_Err;
    if (suffix.len && suffix.ptr[0] == 'f') {
        bool nondecimal = symbol.len >= 2 && symbol.ptr[0] == '0' && radix(symbol.ptr[1]) != 10;
        return !nondecimal && float_suffix(suffix);
    }
    if (suffix.len) {
        static const char* const integers[] = {"isize", "i8", "i16", "i32", "i64", "i128",
                                               "usize", "u8", "u16", "u32", "u64", "u128"};
        bool known = false;
        for (size_t i = 0; i < sizeof(integers) / sizeof(integers[0]); ++i) {
            if (sv_eq_cstr(suffix, integers[i])) { known = true; break; }
        }
        if (!known) return false;
    }
    return valid_integer(symbol);
}

bool rust_format_meta_list(uint32_t start, uint32_t end, RustFormatMetaTokenAt token,
                           RustFormatMetaListItem item, void* context) {
    uint32_t index = start;
    while (index < end) {
        uint32_t previous = index;
        if (!item(context, &index, end) || index <= previous) return false;
        if (index >= end) break;
        if (token(context, index) != RUST_TOK_Comma) return false;
        ++index;
    }
    return true;
}

uint8_t rust_format_meta_value(uint32_t* index, uint32_t end, const RustFormatMetaValueOps* ops, void* context) {
    if (*index >= end) return RUST_META_WORD;
    uint8_t token = ops->token(context, *index);
    if (token == RUST_TOK_OpenParen) {
        uint32_t open = *index;
        uint32_t next = ops->tree_end(context, open);
        bool ok = ops->list(context, open, next);
        *index = next;
        return ok ? RUST_META_LIST : RUST_META_INVALID;
    }
    if (rust_format_meta_open(token)) return RUST_META_INVALID;
    if (token != RUST_TOK_Eq) return RUST_META_WORD;

    ++*index;
    if (*index >= end) return RUST_META_INVALID;
    token = ops->token(context, *index);
    if (rust_format_meta_open(token) || rust_format_meta_close(token)) return RUST_META_INVALID;
    return ops->value(context, (*index)++) ? RUST_META_VALUE : RUST_META_INVALID;
}
