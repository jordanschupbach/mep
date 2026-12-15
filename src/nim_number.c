// Numeric literals from Nim's lexer.
#include "nim_number.h"

#include <stdlib.h>
#include <string.h>

typedef struct NumberScanner {
    StrView source;
    NimNumberDiagnostic diagnostic;
    void *context;
} NumberScanner;

static char byte_at(StrView source, int pos) { return pos >= 0 && (size_t)pos < source.len ? source.ptr[pos] : '\0'; }

static bool is_digit(char c) { return c >= '0' && c <= '9'; }
static bool is_octal(char c) { return c >= '0' && c <= '7'; }
static bool is_binary(char c) { return c == '0' || c == '1'; }
static bool is_hex(char c) { return is_digit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'); }
static bool is_letter(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
static bool is_symbol_byte(char c) { return is_letter(c) || is_digit(c) || (unsigned char)c >= 0x80; }
static bool is_float(NimNumberKind kind) { return kind >= NIM_NUM_FLOAT && kind <= NIM_NUM_FLOAT128; }

static bool base_code(char c) {
    return c == 'x' || c == 'X' || c == 'o' || c == 'b' || c == 'B' || c == 'c' || c == 'C';
}

static bool number_continuation(char c) { return base_code(c) || is_hex(c) || c == '_' || c == '\''; }

static bool message_literal_byte(char c) { return is_letter(c) || is_digit(c) || c == '_' || c == '.' || c == '\''; }

static void message_literal(const NumberScanner *scan, int offset, int start, StrView format, bool warning) {
    if (!scan->diagnostic) return;
    int end = start;
    while (message_literal_byte(byte_at(scan->source, end))) ++end;
    const char next = byte_at(scan->source, end);
    const char last = byte_at(scan->source, end - 1);
    if ((next == '+' || next == '-') && (last == 'e' || last == 'E')) {
        ++end;
        while (message_literal_byte(byte_at(scan->source, end))) ++end;
    }

    Str message = STR_INIT;
    const size_t marker = sv_find(format, SV_LIT("$1"), 0);
    if (marker == SV_NPOS) {
        str_append(&message, format);
    } else {
        str_append(&message, sv_sub(format, 0, marker));
        str_append(&message, sv_sub(scan->source, (size_t)start, (size_t)(end - start)));
        str_append(&message, sv_tail(format, marker + 2));
    }
    scan->diagnostic(scan->context, offset, str_view(&message), warning);
    str_free(&message);
}

static int match_digits(const NumberScanner *scan, int *offset, Str *literal, bool (*accept)(char)) {
    int pos = *offset;
    int count = 0;
    while (accept(byte_at(scan->source, pos))) {
        str_push(literal, byte_at(scan->source, pos++));
        ++count;
        if (byte_at(scan->source, pos) == '_') {
            if (!accept(byte_at(scan->source, pos + 1))) {
                if (scan->diagnostic)
                    scan->diagnostic(scan->context, *offset,
                                     SV_LIT("only single underscores may occur in a token and token may not "
                                            "end with an underscore: e.g. '1__1' and '1_' are invalid"),
                                     false);
                break;
            }
            str_push(literal, '_');
            ++pos;
        }
    }
    *offset = pos;
    return count;
}

static int64_t signed_bits(uint64_t bits, bool positive) {
    if (!positive) bits = UINT64_C(0) - bits;
    return bits <= INT64_MAX ? (int64_t)bits : -1 - (int64_t)(UINT64_MAX - bits);
}

static int64_t sign_extend(uint64_t bits, unsigned width) {
    const uint64_t modulus = UINT64_C(1) << width;
    bits &= modulus - 1;
    return bits < modulus / 2 ? (int64_t)bits : -(int64_t)(modulus - bits);
}

// parseutils' parseBiggestInt / parseBiggestUInt over a literal with '_'
// separators: false on overflow or a malformed literal.
static bool parse_int64(StrView s, int64_t *out, bool *overflow) {
    size_t i = 0;
    bool neg = false;
    if (i < s.len && (s.ptr[i] == '+' || s.ptr[i] == '-')) {
        neg = s.ptr[i] == '-';
        i++;
    }
    if (i >= s.len || !is_digit(s.ptr[i])) return false;
    // Accumulate as a negative number so INT64_MIN fits.
    int64_t v = 0;
    for (; i < s.len; i++) {
        if (s.ptr[i] == '_') continue;
        if (!is_digit(s.ptr[i])) return false;
        int d = s.ptr[i] - '0';
        if (v < (INT64_MIN + d) / 10) {
            *overflow = true;
            return false;
        }
        v = v * 10 - d;
    }
    if (!neg) {
        if (v == INT64_MIN) {
            *overflow = true;
            return false;
        }
        v = -v;
    }
    *out = v;
    return true;
}

static bool parse_uint64(StrView s, uint64_t *out, bool *overflow) {
    size_t i = 0;
    if (i < s.len && s.ptr[i] == '+') i++;
    if (i < s.len && s.ptr[i] == '-') {
        *overflow = true; // parseBiggestUInt rejects a sign: out of range
        return false;
    }
    if (i >= s.len || !is_digit(s.ptr[i])) return false;
    uint64_t v = 0;
    for (; i < s.len; i++) {
        if (s.ptr[i] == '_') continue;
        if (!is_digit(s.ptr[i])) return false;
        uint64_t d = (uint64_t)(s.ptr[i] - '0');
        if (v > (UINT64_MAX - d) / 10) {
            *overflow = true;
            return false;
        }
        v = v * 10 + d;
    }
    *out = v;
    return true;
}

NimNumber nim_number_scan(StrView source, int start, NimNumberDiagnostic diagnostic, void *context) {
    const NumberScanner scan = {source, diagnostic, context};
#define B(pos) byte_at(source, (pos))
    uint64_t xi = 0;
    int num_digits = 0;
    NimNumber tok = {0};
    int bufpos = start;
    bool positive = true;
    if (B(bufpos) == '-') {
        str_push(&tok.literal, B(bufpos++));
        positive = false;
    }
    const int startpos = bufpos;

    if (B(bufpos) == '0' && (base_code(B(bufpos + 1)) || B(bufpos + 1) == 'O')) {
        str_push(&tok.literal, '0');
        bufpos++;
        switch (B(bufpos)) {
            case 'c':
            case 'C':
                message_literal(
                    &scan, bufpos, startpos,
                    SV_LIT("$1 will soon be invalid for oct literals; Use '0o' for octals. 'c', 'C' prefix"), true);
                str_push(&tok.literal, 'c');
                bufpos++;
                num_digits = match_digits(&scan, &bufpos, &tok.literal, is_octal);
                break;
            case 'O':
                message_literal(&scan, bufpos, startpos,
                                SV_LIT("$1 is an invalid int literal; For octal literals use the '0o' prefix."), false);
                break;
            case 'x':
            case 'X':
                str_push(&tok.literal, 'x');
                bufpos++;
                num_digits = match_digits(&scan, &bufpos, &tok.literal, is_hex);
                break;
            case 'o':
                str_push(&tok.literal, 'o');
                bufpos++;
                num_digits = match_digits(&scan, &bufpos, &tok.literal, is_octal);
                break;
            case 'b':
            case 'B':
                str_push(&tok.literal, 'b');
                bufpos++;
                num_digits = match_digits(&scan, &bufpos, &tok.literal, is_binary);
                break;
            default:
                break;
        }
        if (num_digits == 0) message_literal(&scan, bufpos, startpos, SV_LIT("invalid number: '$1'"), false);
    } else {
        match_digits(&scan, &bufpos, &tok.literal, is_digit);
        if (B(bufpos) == '.' && is_digit(B(bufpos + 1))) {
            tok.kind = NIM_NUM_FLOAT;
            str_push(&tok.literal, '.');
            bufpos++;
            match_digits(&scan, &bufpos, &tok.literal, is_digit);
        }
        if (B(bufpos) == 'e' || B(bufpos) == 'E') {
            tok.kind = NIM_NUM_FLOAT;
            str_push(&tok.literal, B(bufpos++));
            if (B(bufpos) == '+' || B(bufpos) == '-') str_push(&tok.literal, B(bufpos++));
            match_digits(&scan, &bufpos, &tok.literal, is_digit);
        }
    }
    const int endpos = bufpos;
    int post = endpos;
    char pc = B(post);
    if (pc == '\'' || pc == 'f' || pc == 'F' || pc == 'd' || pc == 'D' || pc == 'i' || pc == 'I' || pc == 'u' ||
        pc == 'U') {
        const int err_pos = post;
        bool custom_possible = false;
        if (B(post) == '\'') {
            post++;
            custom_possible = true;
        }
        if (is_symbol_byte(B(post))) {
            const int suffix_start = post;
            while (true) {
                post++;
                if (!is_symbol_byte(B(post)) && B(post) != '_') break;
            }
            const StrView suffix = sv_make(source.ptr + suffix_start, (size_t)(post - suffix_start));
            if (sv_eq_ignore_ascii_case(suffix, SV_LIT("f")) || sv_eq_ignore_ascii_case(suffix, SV_LIT("f32")))
                tok.kind = NIM_NUM_FLOAT32;
            else if (sv_eq_ignore_ascii_case(suffix, SV_LIT("d")) || sv_eq_ignore_ascii_case(suffix, SV_LIT("f64")))
                tok.kind = NIM_NUM_FLOAT64;
            else if (sv_eq_ignore_ascii_case(suffix, SV_LIT("f128")))
                tok.kind = NIM_NUM_FLOAT128;
            else if (sv_eq_ignore_ascii_case(suffix, SV_LIT("i8")))
                tok.kind = NIM_NUM_INT8;
            else if (sv_eq_ignore_ascii_case(suffix, SV_LIT("i16")))
                tok.kind = NIM_NUM_INT16;
            else if (sv_eq_ignore_ascii_case(suffix, SV_LIT("i32")))
                tok.kind = NIM_NUM_INT32;
            else if (sv_eq_ignore_ascii_case(suffix, SV_LIT("i64")))
                tok.kind = NIM_NUM_INT64;
            else if (sv_eq_ignore_ascii_case(suffix, SV_LIT("u")))
                tok.kind = NIM_NUM_UINT;
            else if (sv_eq_ignore_ascii_case(suffix, SV_LIT("u8")))
                tok.kind = NIM_NUM_UINT8;
            else if (sv_eq_ignore_ascii_case(suffix, SV_LIT("u16")))
                tok.kind = NIM_NUM_UINT16;
            else if (sv_eq_ignore_ascii_case(suffix, SV_LIT("u32")))
                tok.kind = NIM_NUM_UINT32;
            else if (sv_eq_ignore_ascii_case(suffix, SV_LIT("u64")))
                tok.kind = NIM_NUM_UINT64;
            else if (custom_possible) {
                tok.integer = (int64_t)(tok.literal.len);
                str_push(&tok.literal, '\'');
                str_append(&tok.literal, suffix);
                tok.kind = NIM_NUM_CUSTOM;
            } else {
                message_literal(&scan, bufpos, err_pos, SV_LIT("invalid number suffix: '$1'"), false);
            }
        } else {
            message_literal(&scan, bufpos, err_pos, SV_LIT("invalid number suffix: '$1'"), false);
        }
    }
    if (number_continuation(B(post)) || (B(post) == '.' && is_digit(B(post + 1))))
        message_literal(&scan, bufpos, startpos, SV_LIT("invalid number: '$1'"), false);

    if (tok.kind != NIM_NUM_CUSTOM) {
        bufpos = startpos;
        int pos = startpos;
        bool value_error = false, overflow = false;
        if (B(pos) == '0' && base_code(B(pos + 1))) {
            pos += 2;
            xi = 0;
            switch (B(pos - 1)) {
                case 'b':
                case 'B':
                    tok.base = 1;
                    while (pos < endpos) {
                        if (B(pos) != '_') xi = (xi << 1) | (uint64_t)(B(pos) - '0');
                        pos++;
                    }
                    break;
                case 'o':
                case 'c':
                case 'C':
                    tok.base = 2;
                    while (pos < endpos) {
                        if (B(pos) != '_') xi = (xi << 3) | (uint64_t)(B(pos) - '0');
                        pos++;
                    }
                    break;
                default: // x, X
                    tok.base = 3;
                    while (pos < endpos) {
                        char c = B(pos);
                        if (c == '_')
                            pos++;
                        else if (is_digit(c)) {
                            xi = (xi << 4) | (uint64_t)(c - '0');
                            pos++;
                        } else if (c >= 'a' && c <= 'f') {
                            xi = (xi << 4) | (uint64_t)(c - 'a' + 10);
                            pos++;
                        } else if (c >= 'A' && c <= 'F') {
                            xi = (xi << 4) | (uint64_t)(c - 'A' + 10);
                            pos++;
                        } else
                            break;
                    }
                    break;
            }
            const int64_t sxi = signed_bits(xi, true);
            switch (tok.kind) {
                case NIM_NUM_INT:
                case NIM_NUM_INT64:
                    tok.integer = signed_bits(xi, positive);
                    break;
                case NIM_NUM_INT8:
                    tok.integer = signed_bits((uint64_t)sign_extend(xi, 8), positive);
                    break;
                case NIM_NUM_INT16:
                    tok.integer = signed_bits((uint64_t)sign_extend(xi, 16), positive);
                    break;
                case NIM_NUM_INT32:
                    tok.integer = signed_bits((uint64_t)sign_extend(xi, 32), positive);
                    break;
                case NIM_NUM_UINT:
                case NIM_NUM_UINT64:
                    tok.integer = signed_bits(xi, positive);
                    break;
                case NIM_NUM_UINT8:
                    tok.integer = signed_bits(xi & 0xff, positive);
                    break;
                case NIM_NUM_UINT16:
                    tok.integer = signed_bits(xi & 0xffff, positive);
                    break;
                case NIM_NUM_UINT32:
                    tok.integer = signed_bits(xi & 0xffffffffu, positive);
                    break;
                case NIM_NUM_FLOAT32: {
                    uint32_t bits = (uint32_t)(xi & 0xffffffffu);
                    float f;
                    memcpy(&f, &bits, sizeof f);
                    tok.floating = positive ? (double)(f) : -((double)(f));
                    break;
                }
                case NIM_NUM_FLOAT64:
                case NIM_NUM_FLOAT: {
                    double d;
                    memcpy(&d, &xi, sizeof d);
                    tok.floating = positive ? d : -(d);
                    break;
                }
                default:
                    break;
            }
            if (tok.base != 0 && tok.kind <= NIM_NUM_UINT64 && num_digits > 0) {
                int bits_per = tok.base == 1 ? 1 : tok.base == 2 ? 3 : 4;
                int width = 64;
                switch (tok.kind) {
                    case NIM_NUM_INT8:
                    case NIM_NUM_UINT8:
                        width = 8;
                        break;
                    case NIM_NUM_INT16:
                    case NIM_NUM_UINT16:
                        width = 16;
                        break;
                    case NIM_NUM_INT32:
                    case NIM_NUM_UINT32:
                        width = 32;
                        break;
                    default:
                        break;
                }
                int max_digits = (width + bits_per - 1) / bits_per;
                if (num_digits > max_digits) {
                    Str message = str_printf("number has %d digits but type only supports %d digits: '$1'", num_digits,
                                             max_digits);
                    message_literal(&scan, bufpos, startpos, str_view(&message), true);
                    str_free(&message);
                }
            }
            if (!is_float(tok.kind)) {
                bool out_of_range = false;
                switch (tok.kind) {
                    case NIM_NUM_UINT8:
                    case NIM_NUM_UINT16:
                    case NIM_NUM_UINT32:
                        out_of_range = tok.integer != sxi;
                        break;
                    case NIM_NUM_INT8:
                        out_of_range = sxi > 255 || sxi < 0;
                        break;
                    case NIM_NUM_INT16:
                        out_of_range = sxi > 65535 || sxi < 0;
                        break;
                    case NIM_NUM_INT32:
                        out_of_range = sxi > 0xffffffffLL || sxi < 0;
                        break;
                    default:
                        break;
                }
                if (out_of_range) message_literal(&scan, bufpos, startpos, SV_LIT("number out of range: '$1'"), false);
            }
        } else {
            if (is_float(tok.kind)) {
                Str digits = STR_INIT;
                for (size_t i = 0; i < tok.literal.len; ++i) {
                    if (tok.literal.ptr[i] != '_') str_push(&digits, tok.literal.ptr[i]);
                }
                tok.floating = strtod(str_cstr(&digits), NULL);
                str_free(&digits);
            } else if (tok.kind == NIM_NUM_UINT64 || tok.kind == NIM_NUM_UINT) {
                uint64_t v = 0;
                if (parse_uint64(str_view(&tok.literal), &v, &overflow))
                    tok.integer = signed_bits(v, true);
                else if (!overflow)
                    value_error = true;
            } else {
                int64_t v = 0;
                if (parse_int64(str_view(&tok.literal), &v, &overflow))
                    tok.integer = v;
                else if (!overflow)
                    value_error = true;
            }
            if (!value_error && !overflow) {
                int64_t n = tok.integer;
                bool out_of_range = false;
                switch (tok.kind) {
                    case NIM_NUM_INT8:
                        out_of_range = n > 127 || n < -128;
                        break;
                    case NIM_NUM_UINT8:
                        out_of_range = n > 255 || n < 0;
                        break;
                    case NIM_NUM_INT16:
                        out_of_range = n > 32767 || n < -32768;
                        break;
                    case NIM_NUM_UINT16:
                        out_of_range = n > 65535 || n < 0;
                        break;
                    case NIM_NUM_INT32:
                        out_of_range = n > 2147483647LL || n < -2147483648LL;
                        break;
                    case NIM_NUM_UINT32:
                        out_of_range = n > 4294967295LL || n < 0;
                        break;
                    default:
                        break;
                }
                if (out_of_range) message_literal(&scan, bufpos, startpos, SV_LIT("number out of range: '$1'"), false);
            }
        }
        if (value_error)
            message_literal(&scan, bufpos, startpos, SV_LIT("invalid number: '$1'"), false);
        else if (overflow)
            message_literal(&scan, bufpos, startpos, SV_LIT("number out of range: '$1'"), false);
        else if (tok.kind == NIM_NUM_INT && (tok.integer > 2147483647LL || tok.integer < -2147483648LL))
            tok.kind = NIM_NUM_INT64;
    }
    tok.end = post;
    return tok;
}
#undef B
