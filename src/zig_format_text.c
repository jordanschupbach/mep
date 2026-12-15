// Formatter text rules ported from Zig. See zig_ast_core.h for the license.
#include "zig_format_text.h"
#include "zig_tokenizer.h"
#include "zig_ast_diagnostics.h"
#include "base/array.h"

#include <string.h>

bool zig_format_has_blank_line(StrView text) {
    unsigned newlines = 0;
    for (size_t i = 0; i < text.len; i++) {
        if (text.ptr[i] == '\n' && ++newlines == 2) return true;
    }
    return false;
}

bool zig_format_whitespace_has_blank_line(StrView text) {
    StrView whitespace = sv_trim_right(text);
    return zig_format_has_blank_line(sv_sub(text, whitespace.len, text.len - whitespace.len));
}

Str zig_format_canonical_comment(StrView comment) {
    Str out = {0};
    for (size_t i = 0; i < comment.len; i++) {
        const char byte = comment.ptr[i];
        if (byte == '\r') continue;
        if (byte == '\t') str_append_cstr(&out, "    ");
        else str_append_n(&out, &byte, 1);
    }
    StrView trimmed = sv_trim_right(str_view(&out));
    StrView content = sv_trim_left(sv_sub(trimmed, 2, trimmed.len));
    if (sv_eq(content, SV_LIT("zig fmt: on")) || sv_eq(content, SV_LIT("zig fmt: off"))) {
        Str directive = str_from_cstr("// ");
        str_append(&directive, content);
        str_free(&out);
        return directive;
    }
    str_truncate(&out, trimmed.len);
    return out;
}

/// std.zig.stringEscape (the `{f}` of fmtString).
void zig_format_escape_string(StrView bytes, Str *out) {
    static const char kHex[] = "0123456789abcdef";
    for (size_t i = 0; i < bytes.len; i++) {
        const char ch = bytes.ptr[i];
        const unsigned char byte = (unsigned char)ch;
        switch (byte) {
            case '\n': str_append_cstr(out, "\\n"); break;
            case '\r': str_append_cstr(out, "\\r"); break;
            case '\t': str_append_cstr(out, "\\t"); break;
            case '\\': str_append_cstr(out, "\\\\"); break;
            case '"': str_append_cstr(out, "\\\""); break;
            case '\'': str_append_n(out, &ch, 1); break;
            default:
                if (byte == ' ' || byte == '!' || (byte >= '#' && byte <= '&') || (byte >= '(' && byte <= '[') ||
                    (byte >= ']' && byte <= '~')) {
                    str_append_n(out, &ch, 1);
                } else {
                    str_append_cstr(out, "\\x");
                    const char hex[] = {kHex[byte >> 4], kHex[byte & 0xF]};
                    str_append_n(out, hex, sizeof(hex));
                }
        }
    }
}

static int hexval(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/// Decode a Zig escape, preserving the tokenizer offset on failure.
/// `offset` moves exactly as Zig's does (past the escape on success; by two,
/// or not at all for a trailing backslash, on failure).
bool zig_format_parse_escape(StrView slice, size_t *offset, uint32_t *out) {
    if (*offset >= slice.len || slice.len - *offset == 1) return false;
    *offset += 2;
    switch (slice.ptr[*offset - 1]) {
        case 'n': *out = '\n'; return true;
        case 'r': *out = '\r'; return true;
        case '\\': *out = '\\'; return true;
        case 't': *out = '\t'; return true;
        case '\'': *out = '\''; return true;
        case '"': *out = '"'; return true;
        case 'x': {
            uint32_t value = 0;
            size_t i = *offset;
            for (; i < *offset + 2; i++) {
                if (i == slice.len) return false;
                const int h = hexval(slice.ptr[i]);
                if (h < 0) return false;
                value = value * 16 + (uint32_t)h;
            }
            *offset = i;
            *out = value;
            return true;
        }
        case 'u': {
            size_t i = *offset;
            if (i >= slice.len || slice.ptr[i] != '{') return false;
            i += 1;
            if (i >= slice.len) return false;
            if (slice.ptr[i] == '}') return false;
            uint32_t value = 0;
            bool closed = false;
            for (; i < slice.len; i++) {
                const char c = slice.ptr[i];
                if (c == '}') {
                    i += 1;
                    closed = true;
                    break;
                }
                const int h = hexval(c);
                if (h < 0) return false;
                value = value * 16 + (uint32_t)h;
                if (value > 0x10ffff) return false;
            }
            if (!closed) return false;
            *offset = i;
            *out = value;
            return true;
        }
        default: return false;
    }
}

/// std.zig.primitives.isPrimitive.
bool zig_format_is_primitive(StrView name) {
    static const char *const names[] = {
        "anyerror", "anyframe", "anyopaque", "bool",     "c_int",   "c_long",         "c_longdouble",
        "c_longlong", "c_char", "c_short",   "c_uint",   "c_ulong", "c_ulonglong",    "c_ushort",
        "comptime_float", "comptime_int", "f128", "f16", "f32", "f64", "f80", "false", "isize", "noreturn",
        "null", "true", "type", "undefined", "usize", "void"};
    for (size_t i = 0; i < sizeof(names) / sizeof(*names); i++)
        if (sv_eq(name, sv_from_cstr(names[i]))) return true;
    if (name.len < 2) return false;
    if (name.ptr[0] != 'i' && name.ptr[0] != 'u') return false;
    for (size_t i = 1; i < name.len; i++)
        if (name.ptr[i] < '0' || name.ptr[i] > '9') return false;
    return true;
}

/// std.zig.isValidId.
bool zig_format_is_identifier(StrView bytes) {
    if (!bytes.len) return false;
    for (size_t i = 0; i < bytes.len; i++) {
        const char c = bytes.ptr[i];
        if (c == '_' || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')) continue;
        if (c >= '0' && c <= '9') {
            if (i == 0) return false;
            continue;
        }
        return false;
    }
    ZigTokenTag keyword;
    return !zig_token_keyword(bytes, &keyword);
}


bool zig_format_write(ZigFormatWriter *writer, StrView bytes) {
    if (writer->no_newline) return !bytes.len || memchr(bytes.ptr, '\n', bytes.len) == NULL;
    str_append(&writer->text, bytes);
    return true;
}

bool zig_format_write_repeat(ZigFormatWriter *writer, char byte, size_t count) {
    if (writer->no_newline) return byte != '\n' || count == 0;
    char chunk[64];
    memset(chunk, (unsigned char)byte, sizeof(chunk));
    while (count > sizeof(chunk)) {
        str_append_n(&writer->text, chunk, sizeof(chunk));
        count -= sizeof(chunk);
    }
    str_append_n(&writer->text, chunk, count);
    return true;
}

size_t zig_format_column_width(StrView text, size_t nonprintable) {
    for (size_t i = 0; i < text.len; i++) {
        unsigned char byte = (unsigned char)text.ptr[i];
        if (byte < 0x20 || byte > 0x7e) return nonprintable;
    }
    return text.len - (text.len && text.ptr[text.len - 1] == ',');
}

int zig_format_cast_kind(StrView name) {
    static const StrView casts[] = {{"ptrCast", 7}, {"alignCast", 9}, {"addrSpaceCast", 13},
                                    {"constCast", 9}, {"volatileCast", 12}};
    for (size_t i = 0; i < sizeof(casts) / sizeof(*casts); i++) {
        if (sv_eq(name, casts[i])) return (int)i;
    }
    return -1;
}

typedef struct CanonToken {
    ZigTokenTag tag;
    Str text;
} CanonToken;

typedef ARRAY(CanonToken) CanonStream;

static Str decode_identifier(StrView spelling) {
    if (spelling.len < 3 || spelling.ptr[0] != '@') return str_from(spelling);
    StrView contents = sv_sub(spelling, 2, spelling.len - 3);
    Str out = {0};
    for (size_t i = 0; i < contents.len;) {
        if (contents.ptr[i] != '\\') {
            str_push(&out, contents.ptr[i++]);
            continue;
        }
        uint32_t codepoint;
        if (!zig_format_parse_escape(contents, &i, &codepoint)) {
            str_free(&out);
            return str_from(spelling);
        }
        if (codepoint >= 0xd800 && codepoint <= 0xdfff) {
            const char raw[] = {(char)(0xe0 | (codepoint >> 12)), (char)(0x80 | ((codepoint >> 6) & 0x3f)),
                                (char)(0x80 | (codepoint & 0x3f))};
            str_append_n(&out, raw, sizeof(raw));
        } else {
            str_push_codepoint(&out, codepoint);
        }
    }
    return out;
}

static void append_comments(CanonStream *stream, StrView source, size_t start, size_t end) {
    for (size_t i = start; i + 1 < end;) {
        if (source.ptr[i] != '/' || source.ptr[i + 1] != '/') {
            i++;
            continue;
        }
        size_t comment = i;
        while (i < end && source.ptr[i] != '\n') i++;
        Str text = zig_format_canonical_comment(sv_sub(source, comment, i - comment));
        array_push(stream, ((CanonToken){ZIG_TOKEN_invalid, text}));
    }
}

static CanonStream canonical_stream(StrView source, ZigAstView ast) {
    CanonStream stream = {0};
    append_comments(&stream, source, 0, ast.token_count ? ast.tokens[0].start : source.len);
    for (size_t i = 0; i < ast.token_count; i++) {
        ZigTokenTag tag = ast.tokens[i].tag;
        if (tag == ZIG_TOKEN_eof) break;
        StrView slice = zig_ast_token_slice(source, ast, (ZigTokenIndex)i);
        Str text;
        switch (tag) {
            case ZIG_TOKEN_identifier: text = decode_identifier(slice); break;
            case ZIG_TOKEN_doc_comment:
            case ZIG_TOKEN_container_doc_comment: text = str_from(sv_trim_right(slice)); break;
            case ZIG_TOKEN_builtin:
                text = str_from(zig_format_cast_kind(sv_sub(slice, 1, slice.len)) >= 0 ? SV_LIT("@<cast>") : slice);
                break;
            default: text = str_from(slice); break;
        }
        array_push(&stream, ((CanonToken){tag, text}));
        size_t end = i + 1 < ast.token_count ? ast.tokens[i + 1].start : source.len;
        append_comments(&stream, source, ast.tokens[i].start + slice.len, end);
    }
    return stream;
}

static bool closing_token(ZigTokenTag tag) {
    return tag == ZIG_TOKEN_r_paren || tag == ZIG_TOKEN_r_bracket || tag == ZIG_TOKEN_r_brace ||
           tag == ZIG_TOKEN_pipe || tag == ZIG_TOKEN_equal_angle_bracket_right || tag == ZIG_TOKEN_colon;
}

static const CanonToken *next_canonical(const CanonStream *stream, size_t *index) {
    while (*index < stream->len) {
        size_t i = (*index)++;
        const CanonToken *token = &stream->items[i];
        ZigTokenTag tag = token->tag;
        if (tag == ZIG_TOKEN_comma || tag == ZIG_TOKEN_keyword_inline) {
            size_t next = i + 1;
            while (next < stream->len && stream->items[next].tag == ZIG_TOKEN_invalid) next++;
            ZigTokenTag following = next < stream->len ? stream->items[next].tag : ZIG_TOKEN_eof;
            if (tag == ZIG_TOKEN_comma ? closing_token(following) : following == ZIG_TOKEN_keyword_fn) continue;
        }
        if (tag == ZIG_TOKEN_keyword_callconv && stream->len - i >= 5 &&
            token[1].tag == ZIG_TOKEN_l_paren && token[2].tag == ZIG_TOKEN_period &&
            token[3].tag == ZIG_TOKEN_identifier && sv_eq(str_view(&token[3].text), SV_LIT("inline")) &&
            token[4].tag == ZIG_TOKEN_r_paren) {
            *index += 4;
            continue;
        }
        return token;
    }
    return NULL;
}

static void free_stream(CanonStream *stream) {
    for (size_t i = 0; i < stream->len; i++) str_free(&stream->items[i].text);
    array_free(stream);
}

bool zig_format_same_tokens(StrView before, ZigAstView before_ast, StrView after, ZigAstView after_ast) {
    CanonStream a = canonical_stream(before, before_ast);
    CanonStream b = canonical_stream(after, after_ast);
    size_t i = 0, j = 0;
    bool same;
    for (;;) {
        const CanonToken *lhs = next_canonical(&a, &i);
        const CanonToken *rhs = next_canonical(&b, &j);
        if (!lhs || !rhs) {
            same = lhs == rhs;
            break;
        }
        if (lhs->tag != rhs->tag || !sv_eq(str_view(&lhs->text), str_view(&rhs->text))) {
            same = false;
            break;
        }
    }
    free_stream(&a);
    free_stream(&b);
    return same;
}


bool zig_format_can_unquote(StrView contents, bool preserve_primitives, bool unquote_underscore) {
    if (!contents.len) return false;
    if (sv_eq(contents, SV_LIT("_"))) return unquote_underscore;
    char name[14];
    size_t count = 0;
    for (size_t i = 0; i < contents.len;) {
        uint32_t byte = (unsigned char)contents.ptr[i];
        if (byte == '\\') {
            if (!zig_format_parse_escape(contents, &i, &byte)) return false;
        } else {
            i++;
        }
        bool alpha = (byte >= 'a' && byte <= 'z') || (byte >= 'A' && byte <= 'Z') || byte == '_';
        if (!alpha && !(count && byte >= '0' && byte <= '9')) return false;
        if (count < sizeof(name)) name[count] = (char)byte;
        count++;
    }
    if (count > sizeof(name)) return true;
    StrView identifier = sv_make(name, count);
    return zig_format_is_identifier(identifier) &&
           (!preserve_primitives || !zig_format_is_primitive(identifier));
}


StrView zig_format_token_slice(StrView source, ZigAstView ast, ZigTokenIndex token) {
    StrView slice = zig_ast_token_slice(source, ast, token);
    ZigTokenTag tag = ast.tokens[token].tag;
    return tag == ZIG_TOKEN_doc_comment || tag == ZIG_TOKEN_container_doc_comment ? sv_trim_right(slice) : slice;
}

bool zig_format_token_range_has_tag(ZigAstView ast, ZigTokenIndex start, ZigTokenIndex end, ZigTokenTag tag) {
    for (ZigTokenIndex token = start; token < end; token++) {
        if (ast.tokens[token].tag == tag) return true;
    }
    return false;
}

bool zig_format_token_range_has_comment(StrView source, ZigAstView ast, ZigTokenIndex start, ZigTokenIndex end) {
    for (ZigTokenIndex token = start; token < end; token++) {
        size_t from = ast.tokens[token].start + zig_ast_token_slice(source, ast, token).len;
        size_t to = ast.tokens[token + 1].start;
        if (from < to && memchr(source.ptr + from, '/', to - from)) return true;
    }
    return false;
}

bool zig_format_token_has_trailing_comment(StrView source, ZigAstView ast, ZigTokenIndex token) {
    size_t from = ast.tokens[token].start + zig_ast_token_slice(source, ast, token).len;
    size_t to = ast.tokens[token + 1].start;
    for (size_t i = from; i < to; i++) {
        if (source.ptr[i] == '\n') return false;
        if (source.ptr[i] == '/') return true;
    }
    return false;
}

bool zig_format_token_has_blank_line(StrView source, ZigAstView ast, ZigTokenIndex token) {
    size_t end = ast.tokens[token].start;
    if (!end) return false;
    if (token && ast.tokens[token - 1].tag == ZIG_TOKEN_doc_comment) return false;
    size_t start = token ? ast.tokens[token - 1].start + zig_format_token_slice(source, ast, token - 1).len : 0;
    if (start >= end) return false;
    StrView gap = sv_sub(source, start, end - start);
    for (size_t i = 1; i < gap.len; i++) {
        if (gap.ptr[i - 1] == '/' && gap.ptr[i] == '/') return false;
    }
    return zig_format_whitespace_has_blank_line(gap);
}
