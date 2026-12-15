#include "fortran_parse_tokens.h"

#include <ctype.h>
#include <string.h>

static bool is_letter(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
static bool is_digit(char c) { return c >= '0' && c <= '9'; }
static bool is_name_char(char c) { return is_letter(c) || is_digit(c) || c == '_' || c == '$'; }
static bool is_blank(char c) { return c == ' ' || c == '\t' || c == '\f' || c == '\v' || c == '\r'; }

static bool ascii_equal(StrView text, const char *word) {
    if (text.len != strlen(word)) return false;
    for (size_t i = 0; i < text.len; ++i) {
        if (tolower((unsigned char)text.ptr[i]) != word[i]) return false;
    }
    return true;
}

typedef struct TokenScan {
    const char *text;
    FortranEmitToken emit;
    void *context;
    StrView previous;
} TokenScan;

static void emit_token(TokenScan *scan, FortranTokenKind kind, size_t first, size_t end) {
    scan->previous = sv_make(scan->text + first, end - first);
    scan->emit(scan->context, kind, first, end);
}

static bool hollerith_ok(StrView previous) {
    return !previous.len || sv_eq(previous, SV_LIT("(")) || sv_eq(previous, SV_LIT(",")) ||
           sv_eq(previous, SV_LIT("/")) || sv_eq(previous, SV_LIT("=")) ||
           sv_eq(previous, SV_LIT("*")) || sv_eq(previous, SV_LIT("(/")) ||
           sv_eq(previous, SV_LIT("["));
}

static size_t hollerith_length(StrView count, size_t available) {
    size_t length = 0;
    for (size_t i = 0; i < count.len; ++i) {
        const size_t digit = (size_t)(count.ptr[i] - '0');
        if (digit > available || length > (available - digit) / 10) return 0;
        length = length * 10 + digit;
    }
    return length;
}

static bool two(StrView text, size_t i, const char *op) {
    return i + 1 < text.len && text.ptr[i] == op[0] && text.ptr[i + 1] == op[1];
}

static size_t quoted_end(StrView source, size_t opening) {
    const char quote = source.ptr[opening];
    size_t i = opening + 1;
    while (i < source.len) {
        if (source.ptr[i++] != quote) continue;
        if (i == source.len || source.ptr[i] != quote) break;
        ++i;
    }
    return i;
}

void fortran_scan_tokens(StrView source, FortranEmitToken emit, void *context) {
    const char *text = source.ptr;
    const size_t n = source.len;
    TokenScan scan = {.text = text, .emit = emit, .context = context};
    size_t i = 0;
    while (i < n) {
        char c = text[i];
        if (is_blank(c)) {
            i++;
            continue;
        }
        size_t b = i;
        if (is_letter(c)) {
            while (i < n && is_name_char(text[i])) i++;
            // kind-prefixed string: c_char_'x'
            if (i < n && (text[i] == '\'' || text[i] == '"') && text[i - 1] == '_') {
                i = quoted_end(source, i);
                emit_token(&scan, FORTRAN_TOKEN_STRING, b, i);
                continue;
            }
            // BOZ: b'101' o'7' z'ff' x'ff'
            if (i == b + 1 && i < n && (text[i] == '\'' || text[i] == '"')) {
                char l = (char)tolower((unsigned char)c);
                if (l == 'b' || l == 'o' || l == 'z' || l == 'x') {
                    char q = text[i++];
                    while (i < n && text[i] != q) i++;
                    if (i < n) i++;
                    emit_token(&scan, FORTRAN_TOKEN_BOZ, b, i);
                    continue;
                }
            }
            emit_token(&scan, FORTRAN_TOKEN_NAME, b, i);
            continue;
        }
        if (is_digit(c) || (c == '.' && i + 1 < n && is_digit(text[i + 1]))) {
            bool real = false;
            while (i < n && is_digit(text[i])) i++;
            // Hollerith: 5Hhello
            if (i < n && (text[i] == 'h' || text[i] == 'H') && i > b && hollerith_ok(scan.previous)) {
                const size_t len = hollerith_length(sv_make(text + b, i - b), n - i - 1);
                if (len) {
                    const size_t e = i + 1 + len;
                    emit_token(&scan, FORTRAN_TOKEN_HOLLERITH, b, e);
                    i = e;
                    continue;
                }
            }
            if (i < n && text[i] == '.') {
                // 1.eq.2 is 1 .eq. 2; 1.e5 / 1.d0 are reals; 1. is a real
                size_t j = i + 1;
                while (j < n && is_letter(text[j])) j++;
                const int lead = j > i + 1 ? tolower((unsigned char)text[i + 1]) : 0;
                const bool exponent = lead == 'e' || lead == 'd' || lead == 'q';
                const bool dotop = j > i + 1 && j < n && text[j] == '.' &&
                    (!exponent || j - i - 1 > 1);
                if (!dotop) {
                    real = true;
                    i++;
                    while (i < n && is_digit(text[i])) i++;
                }
            }
            if (i < n && (text[i] == 'e' || text[i] == 'E' || text[i] == 'd' || text[i] == 'D' || text[i] == 'q' ||
                          text[i] == 'Q')) {
                size_t j = i + 1;
                if (j < n && (text[j] == '+' || text[j] == '-')) j++;
                if (j < n && is_digit(text[j])) {
                    real = true;
                    i = j;
                    while (i < n && is_digit(text[i])) i++;
                }
            }
            // kind: 1_8, 1.0_dp
            if (i + 1 < n && text[i] == '_' && (is_name_char(text[i + 1]))) {
                size_t j = i + 1;
                while (j < n && is_name_char(text[j])) j++;
                if (j < n && (text[j] == '\'' || text[j] == '"') && !real) {
                    // 1_'abc'
                    i = quoted_end(source, j);
                    emit_token(&scan, FORTRAN_TOKEN_STRING, b, i);
                    continue;
                }
                i = j;
            } else if (i + 1 < n && text[i] == '_' && (text[i + 1] == '\'' || text[i + 1] == '"') && !real) {
                i = quoted_end(source, i + 1);
                emit_token(&scan, FORTRAN_TOKEN_STRING, b, i);
                continue;
            }
            emit_token(&scan, real ? FORTRAN_TOKEN_REAL : FORTRAN_TOKEN_INT, b, i);
            continue;
        }
        if (c == '.') {
            size_t j = i + 1;
            while (j < n && is_letter(text[j])) j++;
            if (j > i + 1 && j < n && text[j] == '.') {
                StrView w = sv_make(text + i + 1, j - i - 1);
                i = j + 1;
                if (ascii_equal(w, "true") || ascii_equal(w, "false")) {
                    if (i + 1 < n && text[i] == '_' && is_name_char(text[i + 1])) {
                        i++;
                        while (i < n && is_name_char(text[i])) i++;
                    }
                    emit_token(&scan, FORTRAN_TOKEN_LOGICAL, b, i);
                } else {
                    emit_token(&scan, FORTRAN_TOKEN_DOT_OP, b, i);
                }
                continue;
            }
            i++;
            emit_token(&scan, FORTRAN_TOKEN_OP, b, i);
            continue;
        }
        if (c == '\'' || c == '"') {
            i = quoted_end(source, i);
            // 'ff'x suffix BOZ
            if (i < n && strchr("bBoOzZxX", text[i]) && (i + 1 >= n || !is_name_char(text[i + 1]))) {
                bool hex = true;
                for (size_t k = b + 1; k + 1 < i; k++) hex = hex && isxdigit((unsigned char)text[k]);
                if (hex && i > b + 2) {
                    i++;
                    emit_token(&scan, FORTRAN_TOKEN_BOZ, b, i);
                    continue;
                }
            }
            emit_token(&scan, FORTRAN_TOKEN_STRING, b, i);
            continue;
        }
        if (two(source, i, "**") || two(source, i, "//") || two(source, i, "==") || two(source, i, "/=") || two(source, i, "<=") || two(source, i, ">=") || two(source, i, "=>") || two(source, i, "::")) {
            // `(//)` and `(/=)` in a generic spec; `a//b`
            i += 2;
            emit_token(&scan, FORTRAN_TOKEN_OP, b, i);
            continue;
        }
        if (two(source, i, "(/")) {
            char after = i + 2 < n ? text[i + 2] : '\0';
            size_t k = i + 2;
            while (k < n && is_blank(text[k])) k++;
            char nb = k < n ? text[k] : '\0';
            if (after != '/' && after != '=' && nb != ')') {
                i += 2;
                emit_token(&scan, FORTRAN_TOKEN_OP, b, i);
                continue;
            }
        }
        if (two(source, i, "/)") && !sv_eq(scan.previous, SV_LIT("("))) {
            i += 2;
            emit_token(&scan, FORTRAN_TOKEN_OP, b, i);
            continue;
        }
        i++;
        emit_token(&scan, FORTRAN_TOKEN_OP, b, i);
    }
}

static StrView source_suffix(StrView path) {
    const size_t dot = sv_rfind_char(path, '.');
    if (dot == SV_NPOS) return SV_LIT("");
    const StrView suffix = sv_sub(path, dot + 1, path.len - dot - 1);
    if (sv_find_char(suffix, '/', 0) != SV_NPOS || sv_find_char(suffix, '\\', 0) != SV_NPOS) return SV_LIT("");
    return suffix;
}

bool fortran_path_fixed_form(StrView path) {
    const StrView suffix = source_suffix(path);
    return ascii_equal(suffix, "f") || ascii_equal(suffix, "for") || ascii_equal(suffix, "ftn") ||
           ascii_equal(suffix, "fpp") || ascii_equal(suffix, "f77");
}

bool fortran_path_preprocessed(StrView path) {
    const StrView suffix = source_suffix(path);
    return suffix.len && (ascii_equal(suffix, "fpp") || isupper((unsigned char)suffix.ptr[0]));
}

StrList fortran_source_lines(StrView source) {
    StrList lines = STRLIST_INIT;
    size_t first = 0;
    for (;;) {
        const size_t newline = sv_find_char(source, '\n', first);
        size_t last = newline == SV_NPOS ? source.len : newline;
        if (last > first && source.ptr[last - 1] == '\r') --last;
        strlist_push(&lines, sv_sub(source, first, last - first));
        if (newline == SV_NPOS) return lines;
        first = newline + 1;
    }
}

static uint32_t source_code_unit(const unsigned char *bytes, size_t width, bool big_endian) {
    uint32_t value = 0;
    for (size_t i = 0; i < width; ++i) {
        value = (value << 8) | bytes[big_endian ? i : width - 1 - i];
    }
    return value;
}

Str fortran_decode_source(StrView bytes) {
    if (sv_starts_with(bytes, SV_LIT("\xef\xbb\xbf"))) return str_from(sv_sub(bytes, 3, bytes.len - 3));
    size_t width = 0;
    bool big_endian = false;
    if (sv_starts_with(bytes, SV_LIT("\0\0\xfe\xff"))) {
        width = 4;
        big_endian = true;
    } else if (sv_starts_with(bytes, SV_LIT("\xff\xfe\0\0"))) {
        width = 4;
    } else if (sv_starts_with(bytes, SV_LIT("\xfe\xff"))) {
        width = 2;
        big_endian = true;
    } else if (sv_starts_with(bytes, SV_LIT("\xff\xfe"))) {
        width = 2;
    }
    if (!width) return str_from(bytes);

    Str source = STR_INIT;
    const unsigned char *data = (const unsigned char *)bytes.ptr;
    for (size_t i = width; bytes.len - i >= width; i += width) {
        uint32_t value = source_code_unit(data + i, width, big_endian);
        if (width == 2 && value >= 0xd800 && value < 0xdc00 && bytes.len - i >= 2 * width) {
            const uint32_t next = source_code_unit(data + i + width, width, big_endian);
            if (next >= 0xdc00 && next < 0xe000) {
                value = 0x10000 + ((value - 0xd800) << 10) + next - 0xdc00;
                i += width;
            }
        }
        if (value >= 0xd800 && value < 0xe000) {
            // Keep the original reader's byte encoding of lone surrogates.
            const char raw[] = {(char)(0xe0 | (value >> 12)), (char)(0x80 | ((value >> 6) & 0x3f)),
                                (char)(0x80 | (value & 0x3f))};
            str_append(&source, sv_make(raw, sizeof(raw)));
        } else {
            char encoded[4];
            const size_t count = utf8_encode(value > 0x10ffff ? '?' : value, encoded);
            str_append(&source, sv_make(encoded, count));
        }
    }
    return source;
}
