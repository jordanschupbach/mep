// String and character literals from Nim's compiler/lexer.nim.
#include "nim_literal.h"

typedef struct LiteralScanner {
    NimLexCursor *cursor;
    NimLiteralDiagnostic diagnostic;
    void *context;
} LiteralScanner;

static char byte_at(const NimLexCursor *cursor, int pos) {
    return pos >= 0 && (size_t)pos < cursor->source.len ? cursor->source.ptr[pos] : '\0';
}

int nim_lex_newline(NimLexCursor *cursor, int pos) {
    const char c = byte_at(cursor, pos);
    if (c != '\r' && c != '\n') return pos;
    ++pos;
    if (c == '\r' && byte_at(cursor, pos) == '\n') ++pos;
    ++cursor->line;
    cursor->line_start = pos;
    return pos;
}

static void report_at(const LiteralScanner *scan, int line, int col, StrView message, bool warning) {
    if (scan->diagnostic) scan->diagnostic(scan->context, line, col, message, warning);
}

static void report(const LiteralScanner *scan, StrView message, bool warning) {
    const NimLexCursor *cursor = scan->cursor;
    const int offset = cursor->pos - cursor->line_start;
    report_at(scan, cursor->line, offset < 0 ? -offset : offset, message, warning);
}

static void report_invalid_hex(const LiteralScanner *scan, char c) {
    if (!scan->diagnostic) return;
    Str message = str_from(SV_LIT("expected a hex digit, but found: "));
    str_push(&message, c);
    str_append_cstr(&message, "; maybe prepend with 0");
    report(scan, str_view(&message), false);
    str_free(&message);
}

static void hex_digit(const LiteralScanner *scan, uint32_t *value, int position) {
    NimLexCursor *cursor = scan->cursor;
    const char c = byte_at(cursor, cursor->pos);
    unsigned int digit;
    if (c >= '0' && c <= '9') {
        digit = (unsigned int)(c - '0');
    } else if (c >= 'a' && c <= 'f') {
        digit = (unsigned int)(c - 'a' + 10);
    } else if (c >= 'A' && c <= 'F') {
        digit = (unsigned int)(c - 'A' + 10);
    } else {
        if (c != '"' && c != '\'') {
            report_invalid_hex(scan, c);
            ++cursor->pos;
        } else {
            if (position <= 1) report_invalid_hex(scan, c);
            if (position == 0) ++cursor->pos;
        }
        return;
    }
    *value = (*value << 4) | digit;
    ++cursor->pos;
}

// Retain the compiler's historical encoding of values above Unicode's range.
static void add_codepoint(Str *text, uint32_t value) {
    if (value <= 0x7f) {
        str_push(text, (char)value);
        return;
    }
    if (value > 0x7fffffff) return;
    unsigned int following;
    uint32_t prefix;
    if (value <= 0x7ff) {
        following = 1;
        prefix = 0xc0;
    } else if (value <= 0xffff) {
        following = 2;
        prefix = 0xe0;
    } else if (value <= 0x1fffff) {
        following = 3;
        prefix = 0xf0;
    } else if (value <= 0x3ffffff) {
        following = 4;
        prefix = 0xf8;
    } else {
        following = 5;
        prefix = 0xfc;
    }
    str_push(text, (char)(prefix | (value >> (following * 6))));
    while (following != 0) {
        --following;
        str_push(text, (char)(0x80 | ((value >> (following * 6)) & 63)));
    }
}

static void unicode_escape(const LiteralScanner *scan, Str *text) {
    NimLexCursor *cursor = scan->cursor;
    ++cursor->pos;
    uint32_t value = 0;
    if (byte_at(cursor, cursor->pos) == '{') {
        const int start = ++cursor->pos;
        int guard = 0;
        while (byte_at(cursor, cursor->pos) != '}') {
            if ((size_t)cursor->pos >= cursor->source.len) break;
            hex_digit(scan, &value, 0);
            // The old accumulator was signed; wrapped negative values were not clamped.
            if (value > 0x7ffffff && value <= INT32_MAX) value = 0x7ffffff + (value & 0xf);
            if (++guard > (1 << 20)) break;
        }
        if (start == cursor->pos) report(scan, SV_LIT("Unicode codepoint cannot be empty"), false);
        ++cursor->pos;
        if (value > 0x10ffff && value <= INT32_MAX) {
            Str message = str_from(SV_LIT("Unicode codepoint must be lower than 0x10FFFF, but was: "));
            str_append(&message, sv_sub(cursor->source, (size_t)start, (size_t)(cursor->pos - 1 - start)));
            report(scan, str_view(&message), false);
            str_free(&message);
        }
    } else {
        for (int i = 1; i <= 4; ++i) hex_digit(scan, &value, i);
    }
    add_codepoint(text, value);
}

static bool digit(char c) { return c >= '0' && c <= '9'; }

static void escape_char(const LiteralScanner *scan, Str *text, bool character) {
    NimLexCursor *cursor = scan->cursor;
    const char c = byte_at(cursor, ++cursor->pos);
    char decoded;
    switch (c) {
        case 'n': case 'N': case 'l': case 'L': decoded = '\n'; break;
        case 'p': case 'P':
            if (character) report(scan, SV_LIT("\\p not allowed in character literal"), false);
            decoded = '\n';
            break;
        case 'r': case 'R': case 'c': case 'C': decoded = '\r'; break;
        case 'f': case 'F': decoded = '\f'; break;
        case 'e': case 'E': decoded = '\x1b'; break;
        case 'a': case 'A': decoded = '\a'; break;
        case 'b': case 'B': decoded = '\b'; break;
        case 'v': case 'V': decoded = '\v'; break;
        case 't': case 'T': decoded = '\t'; break;
        case '\'': case '"': case '\\': decoded = c; break;
        case 'x': case 'X': {
            ++cursor->pos;
            uint32_t value = 0;
            hex_digit(scan, &value, 1);
            hex_digit(scan, &value, 2);
            str_push(text, (char)(value & 0xff));
            return;
        }
        case 'u': case 'U':
            if (character) report(scan, SV_LIT("\\u not allowed in character literal"), false);
            unicode_escape(scan, text);
            return;
        default: {
            if (!digit(c)) {
                report(scan, SV_LIT("invalid character constant"), false);
                return;
            }
            if (c == '0' && digit(byte_at(cursor, cursor->pos + 1)))
                report(scan, SV_LIT("octal escape sequences do not exist; leading zero is ignored"), true);
            unsigned int value = 0;
            while (digit(byte_at(cursor, cursor->pos))) {
                if (value <= 255) value = value * 10 + (unsigned int)(byte_at(cursor, cursor->pos) - '0');
                ++cursor->pos;
            }
            if (value <= 255) str_push(text, (char)value);
            else report(scan, SV_LIT("invalid character constant"), false);
            return;
        }
    }
    str_push(text, decoded);
    ++cursor->pos;
}

static void scan_triple(const LiteralScanner *scan, NimLiteral *out, int pos) {
    NimLexCursor *cursor = scan->cursor;
    const int line = cursor->line;
    if (byte_at(cursor, pos) == ' ' || byte_at(cursor, pos) == '\t') {
        int next = pos + 1;
        while (byte_at(cursor, next) == ' ' || byte_at(cursor, next) == '\t') ++next;
        if (byte_at(cursor, next) == '\r' || byte_at(cursor, next) == '\n') pos = next;
    }
    pos = nim_lex_newline(cursor, pos);
    for (;;) {
        const char c = byte_at(cursor, pos);
        if (c == '"' && byte_at(cursor, pos + 1) == '"' && byte_at(cursor, pos + 2) == '"' &&
            byte_at(cursor, pos + 3) != '"') {
            out->offset_b = pos + 2;
            cursor->pos = pos + 3;
            return;
        }
        if (c == '\0') {
            out->offset_b = pos;
            report_at(scan, line, 0, SV_LIT("closing \"\"\" expected, but end of file reached"), false);
            cursor->pos = pos;
            return;
        }
        if (c == '\r' || c == '\n') {
            out->offset_b = pos;
            pos = nim_lex_newline(cursor, pos);
            str_push(&out->text, '\n');
        } else {
            str_push(&out->text, c);
            ++pos;
        }
    }
}

NimLiteral nim_string_scan(NimLexCursor *cursor, NimStringMode mode, NimLiteralDiagnostic diagnostic, void *context) {
    const LiteralScanner scan = {cursor, diagnostic, context};
    int pos = cursor->pos;
    NimLiteral out = {.offset_a = pos - (mode == NIM_STRING_RAW ? 1 : 0)};
    ++pos;
    if (byte_at(cursor, pos) == '"' && byte_at(cursor, pos + 1) == '"') {
        out.triple = true;
        scan_triple(&scan, &out, pos + 2);
        return out;
    }

    for (;;) {
        const char c = byte_at(cursor, pos);
        if (c == '"') {
            if (mode == NIM_STRING_NORMAL || byte_at(cursor, pos + 1) != '"') {
                out.offset_b = pos++;
                break;
            }
            pos += 2;
            str_push(&out.text, '"');
        } else if (c == '\r' || c == '\n' || c == '\0') {
            out.offset_b = pos;
            cursor->pos = pos;
            report(&scan, SV_LIT("closing \" expected"), false);
            break;
        } else if (c == '\\' && mode == NIM_STRING_NORMAL) {
            cursor->pos = pos;
            escape_char(&scan, &out.text, false);
            pos = cursor->pos;
        } else {
            str_push(&out.text, c);
            ++pos;
        }
    }
    cursor->pos = pos;
    return out;
}

NimLiteral nim_character_scan(NimLexCursor *cursor, NimLiteralDiagnostic diagnostic, void *context) {
    const LiteralScanner scan = {cursor, diagnostic, context};
    const int start = cursor->pos;
    NimLiteral out = {.offset_a = start};
    const char c = byte_at(cursor, ++cursor->pos);
    if ((unsigned char)c < ' ' || c == '\'') {
        report(&scan, SV_LIT("invalid character literal"), false);
        str_push(&out.text, c);
    } else if (c == '\\') {
        escape_char(&scan, &out.text, true);
    } else {
        str_push(&out.text, c);
        ++cursor->pos;
    }
    if (byte_at(cursor, cursor->pos) == '\'') {
        out.offset_b = cursor->pos++;
    } else {
        if (start > 0 && byte_at(cursor, start - 1) == '`') {
            str_clear(&out.text);
            str_push(&out.text, '\'');
            cursor->pos = start + 1;
        } else {
            report(&scan, SV_LIT("missing closing ' for character literal"), false);
        }
        out.offset_b = cursor->pos;
    }
    return out;
}
