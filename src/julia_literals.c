// Ported from JuliaSyntax.jl 0.4.10 literal_parsing.jl (MIT "Expat" licence,
// Copyright (c) 2021 Julia Computing and contributors).

#include "julia_literals.h"

#include <errno.h>
#include <math.h>

#include "julia_parse_kinds.h"
#include "julia_unicode.h"

uint32_t julia_read_char_io(StrView text, size_t pos, size_t *length) {
    // IO consumes invalid leading bytes of five or more ones individually.
    unsigned char lead = (unsigned char)text.ptr[pos];
    if (lead < 0xf8u) return julia_read_char_str(text, pos, length);
    *length = 1;
    return (uint32_t)lead << 24;
}

static Str normalize_float(StrView text, bool single) {
    Str normalized = {0};
    str_reserve(&normalized, text.len);
    for (size_t i = 0; i < text.len; ++i) {
        unsigned char byte = (unsigned char)text.ptr[i];
        if (byte == '_') continue;
        if (byte == 0xe2u && text.len - i >= 3 && (unsigned char)text.ptr[i + 1] == 0x88u &&
            (unsigned char)text.ptr[i + 2] == 0x92u) {
            str_push(&normalized, '-');
            i += 2;
        } else {
            str_push(&normalized, (char)byte);
        }
    }
    if (single) {
        for (size_t i = normalized.len; i > 0; --i) {
            if (normalized.ptr[i - 1] != 'f') continue;
            normalized.ptr[i - 1] = 'e';
            break;
        }
    }
    return normalized;
}

static JuliaLiteralError validate_float(StrView text, bool single, size_t first, size_t end,
                                        JuliaDiagnostics *diagnostics) {
    Str normalized = normalize_float(sv_sub(text, first - 1, end - first), single);
    errno = 0;
    double value = single ? (double)strtof(str_cstr(&normalized), NULL) : strtod(str_cstr(&normalized), NULL);
    int conversion_errno = errno;
    str_free(&normalized);
    if (conversion_errno != ERANGE) return JULIA_LITERAL_OK;
    if (!(fabs(value) < 1.0)) {
        julia_diagnostics_add(diagnostics, (int64_t)first, (int64_t)end - 1, JULIA_DIAG_ERROR,
                              SV_LIT("overflow in floating point literal"));
        return JULIA_LITERAL_OVERFLOW;
    }
    if (value == 0.0)
        julia_diagnostics_add(diagnostics, (int64_t)first, (int64_t)end - 1, JULIA_DIAG_WARNING,
                              SV_LIT("underflow to zero in floating point literal"));
    return JULIA_LITERAL_OK;
}

static void put_codepoint(Str *out, uint32_t n) {
    if (!out) return;
    // Julia also encodes surrogates here, which a scalar-only UTF-8 encoder rejects.
    if (n < 0x80u) {
        str_push(out, (char)n);
        return;
    }
    unsigned tails = n < 0x800u ? 1u : n < 0x10000u ? 2u : 3u;
    static const uint32_t lead[] = {0, 0xc0u, 0xe0u, 0xf0u};
    str_push(out, (char)(lead[tails] | (n >> (6 * tails))));
    while (tails > 0) {
        --tails;
        str_push(out, (char)(0x80u | ((n >> (6 * tails)) & 0x3fu)));
    }
}

static void put_byte(Str *out, unsigned byte) {
    if (out) str_push(out, (char)byte);
}

static int digit(unsigned char c, unsigned base) {
    unsigned n;
    if (c >= '0' && c <= '9') n = c - '0';
    else if (c >= 'a' && c <= 'f') n = c - 'a' + 10;
    else if (c >= 'A' && c <= 'F') n = c - 'A' + 10;
    else return -1;
    return n < base ? (int)n : -1;
}

static uint32_t read_digits(StrView text, size_t *i, size_t end, unsigned base, unsigned max,
                             uint32_t value) {
    while (max-- && *i + 1 < end) {
        int next = digit((unsigned char)text.ptr[*i], base);
        if (next < 0) break;
        value = value * base + (uint32_t)next;
        ++*i;
    }
    return value;
}

static int simple_escape(unsigned char c) {
    switch (c) {
    case 'n': return '\n';
    case 't': return '\t';
    case 'r': return '\r';
    case 'e': return 0x1b;
    case 'b': return '\b';
    case 'f': return '\f';
    case 'v': return '\v';
    case 'a': return '\a';
    case '\\': case '\'': case '"': case '$': case '`': return c;
    default: return -1;
    }
}

static bool unescape(Str *out, StrView text, size_t first, size_t end, JuliaDiagnostics *diags) {
    bool had_error = false;
    for (size_t i = first; i < end; ++i) {
        unsigned char c = (unsigned char)text.ptr[i - 1];
        if (c != '\\') {
            if (c == '\r') {
                if (i + 1 < end && text.ptr[i] == '\n') ++i;
                c = '\n';
            }
            put_byte(out, c);
            continue;
        }
        size_t start = i++;
        if (i == end) {
            julia_diagnostics_add(diags, (int64_t)start, (int64_t)end - 1, JULIA_DIAG_ERROR,
                                  SV_LIT("invalid escape sequence"));
            return true;
        }
        c = (unsigned char)text.ptr[i - 1];
        const char *error = NULL;
        if (c == 'x' || c == 'u' || c == 'U') {
            size_t before = i;
            unsigned max = c == 'x' ? 2u : c == 'u' ? 4u : 8u;
            uint32_t value = read_digits(text, &i, end, 16, max, 0);
            if (i == before || value > 0x10ffffu)
                error = c == 'x' ? "invalid hex escape sequence" : "invalid unicode escape sequence";
            else if (c == 'x') put_byte(out, value);
            else put_codepoint(out, value);
        } else if (c >= '0' && c <= '7') {
            uint32_t value = read_digits(text, &i, end, 8, 2, (uint32_t)(c - '0'));
            if (value > 255u) error = "invalid octal escape sequence";
            else put_byte(out, value);
        } else {
            int value = simple_escape(c);
            if (value < 0) error = "invalid escape sequence";
            else put_byte(out, (unsigned)value);
        }
        if (error) {
            julia_diagnostics_add(diags, (int64_t)start, (int64_t)i, JULIA_DIAG_ERROR, sv_from_cstr(error));
            had_error = true;
        }
    }
    return had_error;
}

JuliaLiteralError julia_validate_literal(JuliaLiteralKind kind, StrView text, size_t first, size_t end,
                                          JuliaDiagnostics *diagnostics) {
    if (kind == JULIA_LITERAL_FLOAT || kind == JULIA_LITERAL_FLOAT32)
        return validate_float(text, kind == JULIA_LITERAL_FLOAT32, first, end, diagnostics);
    Str decoded = {0};
    bool failed = unescape(kind == JULIA_LITERAL_CHAR ? &decoded : NULL, text, first, end, diagnostics);
    size_t length = 0;
    if (!failed && decoded.len) julia_read_char_io(str_view(&decoded), 0, &length);
    bool overlong = !failed && length < decoded.len;
    str_free(&decoded);

    if (failed) return JULIA_LITERAL_ESCAPE;
    if (!overlong) return JULIA_LITERAL_OK;
    julia_diagnostics_add(diagnostics, (int64_t)first, (int64_t)end - 1, JULIA_DIAG_ERROR,
                          SV_LIT("character literal contains multiple characters"));
    return JULIA_LITERAL_LONG_CHAR;
}

static const char *token_error_description(JuliaKind kind, const JuliaValidationKinds *kinds) {
    // The contiguous JuliaSyntax error kinds start at BEGIN_ERRORS.
    static const char *const descriptions[] = {
        "unterminated multi-line comment #= ... =#",
        "invalid numeric constant",
        "hex float literal must contain `p` or `P`",
        "ambiguous `.` syntax; add whitespace to clarify (eg `1.+2` might be `1.0+2` or `1 .+ 2`)",
        "numeric constant cannot be implicitly multiplied because it ends with `.`",
        "interpolated variable ends with invalid character; use `$(...)` instead",
        "overflow in numeric literal",
        "invalid string escape sequence",
        "character literal contains multiple characters",
        "invalid UTF-8 sequence",
        "invisible character",
        "unknown unicode character",
        "unbalanced bidirectional unicode formatting",
    };
    size_t i = (size_t)(kind - kinds->error_first);
    if (i < sizeof(descriptions) / sizeof(descriptions[0])) return descriptions[i];
    if (kind == kinds->invalid_operator) return "invalid operator";
    if (kind == kinds->double_star)
        return "use `x^y` instead of `x**y` for exponentiation, and `x...` instead of `**x` for splatting";
    return "unknown error token";
}

static bool was_remapped(size_t token, const size_t *remapped, size_t count) {
    for (size_t i = 0; i < count; ++i)
        if (remapped[i] == token) return true;
    return false;
}

static void append_token_error(Str *message, JuliaKind kind, StrView text, const JuliaValidationKinds *kinds) {
    const char *description = token_error_description(kind, kinds);
    if (kind == kinds->invisible || kind == kinds->unknown) {
        size_t length;
        uint32_t character = text.len ? julia_read_char_str(text, 0, &length) : 0;
        if (kind == kinds->unknown && julia_char_identifier(character))
            description = "identifier cannot begin with character";
        str_append_cstr(message, description);
        str_push(message, ' ');
        julia_repr_char(message, character);
        return;
    }
    str_append_cstr(message, description);
    if (kind == kinds->invalid_utf8 || kind == kinds->bidi) {
        str_push(message, ' ');
        julia_repr_string(message, text);
    }
}

void julia_validate_tokens(JuliaParseBuffer *buffer, StrView source, const JuliaValidationKinds *kinds,
                           const size_t *remapped, size_t remapped_count,
                           JuliaDiagnostics *diagnostics) {
    for (size_t i = 1; i < buffer->tokens.len; ++i) {
        JuliaSyntaxToken *token = &buffer->tokens.items[i];
        JuliaKind kind = token->kind, error = kinds->none;
        size_t first = buffer->tokens.items[i - 1].next_byte, end = token->next_byte;
        if (kind == kinds->decimal || kind == kinds->single || kind == kinds->character ||
            (kind == kinds->string && !(token->flags & kinds->raw_string_flag))) {
            JuliaLiteralKind literal = kind == kinds->decimal ? JULIA_LITERAL_FLOAT :
                                       kind == kinds->single ? JULIA_LITERAL_FLOAT32 :
                                       kind == kinds->character ? JULIA_LITERAL_CHAR : JULIA_LITERAL_STRING;
            switch (julia_validate_literal(literal, source, first, end, diagnostics)) {
            case JULIA_LITERAL_OVERFLOW: error = kinds->overflow; break;
            case JULIA_LITERAL_ESCAPE: error = kinds->invalid_escape; break;
            case JULIA_LITERAL_LONG_CHAR: error = kinds->long_character; break;
            case JULIA_LITERAL_OK: break;
            }
        } else if (kind != kinds->error &&
                   ((kind >= kinds->error_first && kind <= kinds->error_last) ||
                    kind == kinds->invalid_operator || kind == kinds->double_star) &&
                   !was_remapped(i + 1, remapped, remapped_count)) {
            Str message = {0};
            append_token_error(&message, kind, sv_sub(source, first - 1, end - first), kinds);
            julia_diagnostics_add(diagnostics, (int64_t)first, (int64_t)end - 1, JULIA_DIAG_ERROR, str_view(&message));
            str_free(&message);
        }
        if (error != kinds->none) {
            token->kind = error;
            token->flags = 0;
        }
    }
    julia_diagnostics_sort(diagnostics);
}
