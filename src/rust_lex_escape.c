// Literal validation ported from rustc-literal-escaper 0.0.7 (MIT OR Apache-2.0).
#include "rust_lex_escape.h"

#include "rust_lex_text.h"

#include <stdio.h>
#include <string.h>

typedef struct {
    const char* data;
    size_t size;
    size_t pos;
} Chars;

/* Read CRLF as one code point while preserving byte offsets. */
static bool chars_next(Chars* chars, uint32_t* c) {
    if (chars->pos >= chars->size) return false;
    if (chars->data[chars->pos] == '\r' && chars->pos + 1 < chars->size &&
        chars->data[chars->pos + 1] == '\n') {
        chars->pos += 2;
        *c = '\n';
        return true;
    }
    size_t len;
    *c = rust_lex_decode_utf8(chars->data, chars->size, chars->pos, &len);
    chars->pos += len;
    return true;
}

static bool chars_peek(const Chars* chars, uint32_t* c) {
    Chars copy = *chars;
    return chars_next(&copy, c);
}

static int hex_digit(uint32_t c) {
    if (c >= '0' && c <= '9') return (int)(c - '0');
    if (c >= 'a' && c <= 'f') return (int)(c - 'a' + 10);
    if (c >= 'A' && c <= 'F') return (int)(c - 'A' + 10);
    return -1;
}

typedef enum { UNIT_STR, UNIT_BYTES, UNIT_CSTR } UKind;

static RustLexEscErr char2unit(UKind k, uint32_t c) {
    switch (k) {
    case UNIT_STR: return RUST_ESCAPE_OK;
    case UNIT_BYTES: return c < 0x80 ? RUST_ESCAPE_OK : RUST_ESCAPE_ERR_NonAsciiCharInByte;
    case UNIT_CSTR: return c == 0 ? RUST_ESCAPE_ERR_NulInCStr : RUST_ESCAPE_OK;
    }
    return RUST_ESCAPE_OK;
}

static bool hex_escape(Chars* chars, uint32_t* out, RustLexEscErr* err) {
    uint32_t hi = 0, lo = 0;
    if (!chars_next(chars, &hi)) {
        *err = RUST_ESCAPE_ERR_TooShortHexEscape;
        return false;
    }
    int h = hex_digit(hi);
    if (h < 0) {
        *err = RUST_ESCAPE_ERR_InvalidCharInHexEscape;
        return false;
    }
    if (!chars_next(chars, &lo)) {
        *err = RUST_ESCAPE_ERR_TooShortHexEscape;
        return false;
    }
    int l = hex_digit(lo);
    if (l < 0) {
        *err = RUST_ESCAPE_ERR_InvalidCharInHexEscape;
        return false;
    }
    *out = (uint32_t)(h * 16 + l);
    return true;
}

static bool unicode_escape(Chars* chars, uint32_t* out, RustLexEscErr* err) {
    uint32_t c = 0;
    if (!chars_next(chars, &c) || c != '{') {
        *err = RUST_ESCAPE_ERR_NoBraceInUnicodeEscape;
        return false;
    }
    if (!chars_next(chars, &c)) {
        *err = RUST_ESCAPE_ERR_UnclosedUnicodeEscape;
        return false;
    }
    if (c == '_') {
        *err = RUST_ESCAPE_ERR_LeadingUnderscoreUnicodeEscape;
        return false;
    }
    if (c == '}') {
        *err = RUST_ESCAPE_ERR_EmptyUnicodeEscape;
        return false;
    }
    int d = hex_digit(c);
    if (d < 0) {
        *err = RUST_ESCAPE_ERR_InvalidCharInUnicodeEscape;
        return false;
    }
    uint32_t value = (uint32_t)(d);
    int n_digits = 1;
    for (;;) {
        if (!chars_next(chars, &c)) {
            *err = RUST_ESCAPE_ERR_UnclosedUnicodeEscape;
            return false;
        }
        if (c == '_') continue;
        if (c == '}') {
            if (n_digits > 6) {
                *err = RUST_ESCAPE_ERR_OverlongUnicodeEscape;
                return false;
            }
            *out = value;
            return true;
        }
        int dd = hex_digit(c);
        if (dd < 0) {
            *err = RUST_ESCAPE_ERR_InvalidCharInUnicodeEscape;
            return false;
        }
        ++n_digits;
        if (n_digits > 6) continue;
        value = value * 16 + (uint32_t)(dd);
    }
}

static RustLexEscErr unescape_1(UKind k, Chars* chars) {
    uint32_t c = 0;
    if (!chars_next(chars, &c)) return RUST_ESCAPE_ERR_LoneSlash;
    if (c == '0') return k == UNIT_CSTR ? RUST_ESCAPE_ERR_NulInCStr : RUST_ESCAPE_OK;
    switch (c) {
    case '"': case 'n': case 'r': case 't': case '\\': case '\'': return RUST_ESCAPE_OK;
    case 'x': {
        uint32_t b = 0;
        RustLexEscErr e = RUST_ESCAPE_ERR_ZeroChars;
        if (!hex_escape(chars, &b, &e)) return e;
        if (k == UNIT_STR) return b < 0x80 ? RUST_ESCAPE_OK : RUST_ESCAPE_ERR_OutOfRangeHexEscape;
        if (k == UNIT_CSTR && b == 0) return RUST_ESCAPE_ERR_NulInCStr;
        return RUST_ESCAPE_OK;
    }
    case 'u': {
        uint32_t v = 0;
        RustLexEscErr e = RUST_ESCAPE_ERR_ZeroChars;
        if (!unicode_escape(chars, &v, &e)) {
            if (k == UNIT_BYTES) return RUST_ESCAPE_ERR_UnicodeEscapeInByte;
            return e;
        }
        if (k == UNIT_BYTES) return RUST_ESCAPE_ERR_UnicodeEscapeInByte;
        if (v > 0x10FFFF) return RUST_ESCAPE_ERR_OutOfRangeUnicodeEscape;
        if (v >= 0xD800 && v <= 0xDFFF) return RUST_ESCAPE_ERR_LoneSurrogateUnicodeEscape;
        return char2unit(k, v);
    }
    default: return RUST_ESCAPE_ERR_InvalidEscape;
    }
}

static RustLexEscErr unescape_single(UKind k, Chars* chars) {
    uint32_t c = 0;
    if (!chars_next(chars, &c)) return RUST_ESCAPE_ERR_ZeroChars;
    RustLexEscErr res;
    if (c == '\\')
        res = unescape_1(k, chars);
    else if (c == '\n' || c == '\t' || c == '\'')
        res = RUST_ESCAPE_ERR_EscapeOnlyChar;
    else if (c == '\r')
        res = RUST_ESCAPE_ERR_BareCarriageReturn;
    else
        res = char2unit(k, c);
    if (res != RUST_ESCAPE_OK) return res;
    uint32_t extra = 0;
    if (chars_next(chars, &extra)) return RUST_ESCAPE_ERR_MoreThanOneChar;
    return res;
}

static void unescape(UKind k, const char* src, size_t size, RustLexEscapeSink sink, void* context) {
    Chars chars = {src, size, 0};
    uint32_t c = 0;
    for (;;) {
        size_t start = chars.pos;
        if (!chars_next(&chars, &c)) break;
        RustLexEscErr res;
        if (c == '\\') {
            uint32_t nx = 0;
            if (chars_peek(&chars, &nx) && nx == '\n') {
                chars_next(&chars, &nx);
                // skip_ascii_whitespace: only warnings, which we drop.
                size_t p = chars.pos;
                while (p < size && (src[p] == ' ' || src[p] == '\t' || src[p] == '\n' || src[p] == '\r')) ++p;
                chars.pos = p;
                continue;
            }
            res = unescape_1(k, &chars);
        } else if (c == '"') {
            res = RUST_ESCAPE_ERR_EscapeOnlyChar;
        } else if (c == '\r') {
            res = RUST_ESCAPE_ERR_BareCarriageReturn;
        } else {
            res = char2unit(k, c);
        }
        if (res != RUST_ESCAPE_OK) sink(context, start, chars.pos, res);
    }
}

static void check_raw(UKind k, const char* src, size_t size, RustLexEscapeSink sink, void* context) {
    Chars chars = {src, size, 0};
    uint32_t c = 0;
    for (;;) {
        size_t start = chars.pos;
        if (!chars_next(&chars, &c)) break;
        RustLexEscErr res;
        if (c == '\r')
            res = RUST_ESCAPE_ERR_BareCarriageReturnInRawString;
        else
            res = char2unit(k, c);
        if (res != RUST_ESCAPE_OK) sink(context, start, chars.pos, res);
    }
}

void rust_lex_check_escapes(const char* src, size_t size, RustLexMode mode, RustLexEscapeSink sink, void* context) {
    switch (mode) {
    case RUST_ESCAPE_Char:
    case RUST_ESCAPE_Byte: {
        Chars chars = {src, size, 0};
        RustLexEscErr u = unescape_single(mode == RUST_ESCAPE_Char ? UNIT_STR : UNIT_BYTES, &chars);
        if (u != RUST_ESCAPE_OK) sink(context, 0, chars.pos, u);
        break;
    }
    case RUST_ESCAPE_Str: unescape(UNIT_STR, src, size, sink, context); break;
    case RUST_ESCAPE_ByteStr: unescape(UNIT_BYTES, src, size, sink, context); break;
    case RUST_ESCAPE_CStr: unescape(UNIT_CSTR, src, size, sink, context); break;
    case RUST_ESCAPE_RawStr: check_raw(UNIT_STR, src, size, sink, context); break;
    case RUST_ESCAPE_RawByteStr: check_raw(UNIT_BYTES, src, size, sink, context); break;
    case RUST_ESCAPE_RawCStr: check_raw(UNIT_CSTR, src, size, sink, context); break;
    }
}

void rust_lex_escaped_char(uint32_t c, char text[16]) {
    if (c >= 0x20 && c <= 0x7E) {
        text[0] = (char)c;
        text[1] = '\0';
        return;
    }
    switch (c) {
    case '\t': memcpy(text, "\\t", 3); return;
    case '\r': memcpy(text, "\\r", 3); return;
    case '\n': memcpy(text, "\\n", 3); return;
    default: snprintf(text, 16, "\\u{%x}", (unsigned)c); return;
    }
}

static size_t last_char_start(const char* literal, size_t lo, size_t hi) {
    size_t pos = hi;
    while (pos > lo && ((unsigned char)literal[pos - 1] & 0xC0) == 0x80) --pos;
    if (pos > lo) --pos;
    while (pos > lo && ((unsigned char)literal[pos] & 0xC0) == 0x80) --pos;
    return pos;
}

void rust_lex_escape_diagnostic(const char* literal, size_t size, RustLexMode mode,
                                size_t lo, size_t hi, RustLexEscErr error,
                                RustLexEscapeDiagnostic* output) {
    output->lo = lo;
    output->hi = hi;
    output->message = NULL;
    const char* prefix;
    bool narrow = true;
    switch (error) {
    case RUST_ESCAPE_ERR_EscapeOnlyChar:
        prefix = mode == RUST_ESCAPE_Byte ? "byte constant must be escaped" : "character constant must be escaped";
        narrow = false;
        break;
    case RUST_ESCAPE_ERR_InvalidEscape:
        prefix = mode == RUST_ESCAPE_Byte || mode == RUST_ESCAPE_ByteStr
            ? "unknown byte escape" : "unknown character escape";
        break;
    case RUST_ESCAPE_ERR_InvalidCharInHexEscape:
        prefix = "invalid character in numeric character escape";
        break;
    case RUST_ESCAPE_ERR_InvalidCharInUnicodeEscape:
        prefix = "invalid character in unicode escape";
        break;
    default: prefix = NULL; break;
    }
    if (prefix) {
        size_t pos = last_char_start(literal, lo, hi);
        size_t width;
        uint32_t c = rust_lex_decode_utf8(literal, size, pos, &width);
        char escaped[16];
        rust_lex_escaped_char(c, escaped);
        snprintf(output->text, sizeof(output->text), "%s: `%s`", prefix, escaped);
        output->message = output->text;
        if (narrow) output->lo = pos;
        return;
    }

    switch (error) {
    case RUST_ESCAPE_ERR_BareCarriageReturn:
        output->message = mode == RUST_ESCAPE_Char || mode == RUST_ESCAPE_Byte
            ? "character constant must be escaped: `\\r`" : "bare CR not allowed in string, use `\\r` instead";
        break;
    case RUST_ESCAPE_ERR_NonAsciiCharInByte:
        output->lo = last_char_start(literal, lo, hi);
        output->message = mode == RUST_ESCAPE_Byte ? "non-ASCII character in byte literal"
            : mode == RUST_ESCAPE_ByteStr ? "non-ASCII character in byte string literal"
            : "non-ASCII character in raw byte string literal";
        break;
    case RUST_ESCAPE_ERR_LeadingUnderscoreUnicodeEscape:
        output->lo = last_char_start(literal, lo, hi);
        output->message = "invalid start of unicode escape: `_`";
        break;
    case RUST_ESCAPE_ERR_LoneSurrogateUnicodeEscape:
    case RUST_ESCAPE_ERR_OutOfRangeUnicodeEscape: output->message = "invalid unicode character escape"; break;
    case RUST_ESCAPE_ERR_MoreThanOneChar: output->message = "character literal may only contain one codepoint"; break;
    case RUST_ESCAPE_ERR_BareCarriageReturnInRawString: output->message = "bare CR not allowed in raw string"; break;
    case RUST_ESCAPE_ERR_TooShortHexEscape: output->message = "numeric character escape is too short"; break;
    case RUST_ESCAPE_ERR_OutOfRangeHexEscape: output->message = "out of range hex escape"; break;
    case RUST_ESCAPE_ERR_OverlongUnicodeEscape: output->message = "overlong unicode escape"; break;
    case RUST_ESCAPE_ERR_UnclosedUnicodeEscape: output->message = "unterminated unicode escape"; break;
    case RUST_ESCAPE_ERR_NoBraceInUnicodeEscape: output->message = "incorrect unicode escape sequence"; break;
    case RUST_ESCAPE_ERR_UnicodeEscapeInByte: output->message = "unicode escape in byte string"; break;
    case RUST_ESCAPE_ERR_EmptyUnicodeEscape: output->message = "empty unicode escape"; break;
    case RUST_ESCAPE_ERR_ZeroChars: output->message = "empty character literal"; break;
    case RUST_ESCAPE_ERR_LoneSlash: output->message = "invalid trailing slash in literal"; break;
    case RUST_ESCAPE_ERR_NulInCStr: output->message = "null characters in C string literals are not supported"; break;
    default: break;
    }
}
