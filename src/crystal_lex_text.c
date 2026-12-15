#include "crystal_lex_text.h"

#include <ctype.h>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>

size_t crystal_utf8_encode(uint32_t c, char out[4]) {
    if (c < 0x80) {
        out[0] = (char)c;
        return 1;
    }
    if (c < 0x800) {
        out[0] = (char)(0xC0 | (c >> 6));
        out[1] = (char)(0x80 | (c & 0x3F));
        return 2;
    }
    if (c < 0x10000) {
        out[0] = (char)(0xE0 | (c >> 12));
        out[1] = (char)(0x80 | ((c >> 6) & 0x3F));
        out[2] = (char)(0x80 | (c & 0x3F));
        return 3;
    }
    out[0] = (char)(0xF0 | (c >> 18));
    out[1] = (char)(0x80 | ((c >> 12) & 0x3F));
    out[2] = (char)(0x80 | ((c >> 6) & 0x3F));
    out[3] = (char)(0x80 | (c & 0x3F));
    return 4;
}

size_t crystal_utf8_length(const char* text, size_t length) {
    size_t count = 0;
    for (size_t i = 0; i < length; ++i)
        if (((unsigned char)text[i] & 0xC0) != 0x80) ++count;
    return count;
}

int crystal_utf8_decode(const char* s, size_t length, size_t i, uint32_t* out, bool* bad) {
    *bad = false;
    if (i >= length) {
        *out = 0;
        return 0;
    }
    const unsigned char b0 = (unsigned char)s[i];
    if (b0 < 0x80) {
        *out = b0;
        return 1;
    }
    int n = 0;
    uint32_t c = 0;
    if ((b0 & 0xE0) == 0xC0) {
        n = 2;
        c = b0 & 0x1F;
    } else if ((b0 & 0xF0) == 0xE0) {
        n = 3;
        c = b0 & 0x0F;
    } else if ((b0 & 0xF8) == 0xF0) {
        n = 4;
        c = b0 & 0x07;
    } else {
        *bad = true;
        *out = b0;
        return 1;
    }
    if ((size_t)n > length - i) {
        *bad = true;
        *out = b0;
        return 1;
    }
    for (int k = 1; k < n; k++) {
        const unsigned char b = (unsigned char)s[i + (size_t)k];
        if ((b & 0xC0) != 0x80) {
            *bad = true;
            *out = b0;
            return 1;
        }
        c = (c << 6) | (b & 0x3F);
    }
    if ((n == 2 && c < 0x80) || (n == 3 && c < 0x800) || (n == 4 && (c < 0x10000 || c > 0x10FFFF)) ||
        (c >= 0xD800 && c <= 0xDFFF)) {
        *bad = true;
        *out = b0;
        return 1;
    }
    *out = c;
    return n;
}

static bool is_printable(uint32_t c) {
    if (c < 0x20 || c == 0x7F) return false;
    if (c >= 0x80 && c < 0xA0) return false;
    if (c == 0x2028 || c == 0x2029 || (c >= 0x202A && c <= 0x202E) || (c >= 0x2066 && c <= 0x2069)) return false;
    if (c >= 0xD800 && c <= 0xDFFF) return false;
    if (c == 0xFEFF) return false;
    return true;
}

static const char* inspect_escape(uint32_t c) {
    switch (c) {
    case '\\': return "\\\\";
    case '\a': return "\\a";
    case '\b': return "\\b";
    case 0x1B: return "\\e";
    case '\f': return "\\f";
    case '\n': return "\\n";
    case '\r': return "\\r";
    case '\t': return "\\t";
    case '\v': return "\\v";
    default: return NULL;
    }
}

void crystal_char_inspect(uint32_t c, CrystalTextSink emit, void* context) {
    emit(context, "'", 1);
    const char* escape = inspect_escape(c);
    if (c == '\'') escape = "\\'";
    else if (c == 0) escape = "\\0";
    if (escape) {
        emit(context, escape, 2);
    } else {
        char buffer[16];
        size_t length;
        if (is_printable(c)) {
            length = crystal_utf8_encode(c, buffer);
        } else {
            snprintf(buffer, sizeof(buffer), "\\u{%04" PRIX32 "}", c);
            length = strlen(buffer);
        }
        emit(context, buffer, length);
    }
    emit(context, "'", 1);
}

void crystal_string_inspect(const char* text, size_t length, CrystalTextSink emit, void* context) {
    emit(context, "\"", 1);
    for (size_t i = 0; i < length;) {
        uint32_t c;
        bool bad;
        int width = crystal_utf8_decode(text, length, i, &c, &bad);
        const char* escape = inspect_escape(c);
        if (c == '"') escape = "\\\"";
        if (c == '#' && length - i > 1 && text[i + 1] == '{') escape = "\\#";
        if (bad) {
            char buffer[8];
            snprintf(buffer, sizeof(buffer), "\\x%02" PRIX32, c);
            emit(context, buffer, strlen(buffer));
        } else if (escape) {
            emit(context, escape, 2);
        } else if (is_printable(c)) {
            emit(context, text + i, (size_t)width);
        } else {
            char buffer[16];
            if (c <= 0xFFFF) snprintf(buffer, sizeof(buffer), "\\u%04" PRIX32, c);
            else snprintf(buffer, sizeof(buffer), "\\u{%" PRIX32 "}", c);
            emit(context, buffer, strlen(buffer));
        }
        i += (size_t)width;
    }
    emit(context, "\"", 1);
}


bool crystal_name_is_ident(const char* name, size_t length) {
    if (length == 0) return false;
    uint32_t codepoint;
    bool bad;
    crystal_utf8_decode(name, length, 0, &codepoint, &bad);
    return crystal_ident_start(codepoint);
}

bool crystal_name_is_setter(const char* name, size_t length) {
    return length != 0 && name[length - 1] == '=' && crystal_name_is_ident(name, length);
}

bool crystal_ident_start(uint32_t c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || c > 0x9F;
}

bool crystal_ident_part(uint32_t c) {
    return crystal_ident_start(c) || (c >= '0' && c <= '9');
}

bool crystal_ident_part_or_end(uint32_t c) {
    return crystal_ident_part(c) || c == '?' || c == '!';
}

static bool starts_with(const char* s, size_t length, size_t at, const char* spelling) {
    size_t count = strlen(spelling);
    return at <= length && count <= length - at && memcmp(s + at, spelling, count) == 0;
}

static bool ident_suffix_byte(const char* s, size_t length, size_t at) {
    if (at >= length) return false;
    unsigned char c = (unsigned char)s[at];
    return isalnum(c) || c == '_' || c >= 0x80 || c == '?' || c == '!';
}

// Crystal's trie can recognize a keyword prefix before reading an identifier.
bool crystal_ident_keyword_prefix(const char* s, size_t length, size_t at) {
    if (starts_with(s, length, at, "as") || starts_with(s, length, at, "nil")) return true;
    if (starts_with(s, length, at, "in")) {
        if (!ident_suffix_byte(s, length, at + 2)) return true;
        return starts_with(s, length, at, "include") || starts_with(s, length, at, "instance_sizeof") ||
               starts_with(s, length, at, "instance_alignof");
    }
    if (starts_with(s, length, at, "of")) {
        if (at + 2 < length && s[at + 2] == 'f') return starts_with(s, length, at, "offsetof");
        return true;
    }
    if (starts_with(s, length, at, "type")) {
        if (at + 4 < length && s[at + 4] == 'o') return starts_with(s, length, at, "typeof");
        return true;
    }
    static const char *const kKeywords[] = {
        "abstract", "alias", "alignof", "annotation", "begin", "break", "case", "class", "def", "do", "else",
        "elsif", "end", "ensure", "enum", "extend", "false", "for", "fun", "if", "is_a?", "lib", "macro", "module",
        "next", "out", "pointerof", "private", "protected", "rescue", "responds_to?", "return", "require", "select",
        "self", "sizeof", "struct", "super", "then", "true", "union", "uninitialized", "unless", "until", "verbatim",
        "when", "while", "with", "yield",
    };
    for (size_t i = 0; i < sizeof(kKeywords) / sizeof(kKeywords[0]); ++i) {
        if (starts_with(s, length, at, kKeywords[i])) return true;
    }
    return false;
}

bool crystal_ident_uppercase(uint32_t c) {
    if (c >= 'A' && c <= 'Z') return true;
    if (c < 0x80) return false;
    // Latin-1, Latin Extended-A/B (even code points are capitals in most
    // of A), Greek and Cyrillic capitals: enough for the identifiers real
    // Crystal code names its constants with.
    if ((c >= 0xC0 && c <= 0xD6) || (c >= 0xD8 && c <= 0xDE)) return true;
    if (c >= 0x100 && c <= 0x17F) return (c % 2) == 0 && c != 0x138;
    if (c >= 0x391 && c <= 0x3AB) return c != 0x3A2;
    if (c >= 0x400 && c <= 0x42F) return true;
    return false;
}


static bool equal_word(const char* word, size_t length, const char* spelling) {
    return strlen(spelling) == length && starts_with(word, length, 0, spelling);
}

CrystalIdentMatch crystal_ident_match(const char* word, size_t length, uint32_t current, uint32_t next) {
    if (equal_word(word, length, "_")) return (CrystalIdentMatch){CRYSTAL_TOK_UNDERSCORE, CRYSTAL_KW_None, true, false};
    if (!crystal_ident_part_or_end(current)) {
        static const struct {
            const char* name;
            CrystalTokenKind kind;
        } magic[] = {
            {"__DIR__", CRYSTAL_TOK_MAGIC_DIR}, {"__FILE__", CRYSTAL_TOK_MAGIC_FILE},
            {"__LINE__", CRYSTAL_TOK_MAGIC_LINE}, {"__END_LINE__", CRYSTAL_TOK_MAGIC_END_LINE},
        };
        for (size_t i = 0; i < sizeof(magic) / sizeof(magic[0]); ++i) {
            if (equal_word(word, length, magic[i].name))
                return (CrystalIdentMatch){magic[i].kind, CRYSTAL_KW_None, true, false};
        }
        CrystalKeyword keyword = crystal_keyword_lookup(word, length);
        if (keyword != CRYSTAL_KW_None)
            return (CrystalIdentMatch){CRYSTAL_TOK_IDENT, keyword, true, false};
    }
    if (current == '?') {
        if (equal_word(word, length, "as")) return (CrystalIdentMatch){CRYSTAL_TOK_IDENT, CRYSTAL_KW_AS_QUESTION, true, true};
        CrystalKeyword keyword = CRYSTAL_KW_None;
        if (equal_word(word, length, "nil")) keyword = CRYSTAL_KW_NIL_QUESTION;
        else if (equal_word(word, length, "is_a")) keyword = CRYSTAL_KW_IS_A_QUESTION;
        else if (equal_word(word, length, "responds_to")) keyword = CRYSTAL_KW_RESPONDS_TO_QUESTION;
        if (keyword != CRYSTAL_KW_None) {
            if (crystal_ident_part_or_end(next)) keyword = CRYSTAL_KW_None;
            return (CrystalIdentMatch){CRYSTAL_TOK_IDENT, keyword, true, true};
        }
    }
    return (CrystalIdentMatch){0};
}

CrystalSpaceResult crystal_scan_space(uint32_t current, const CrystalSpaceOps* ops, void* context) {
    for (;;) {
        if (current == ' ' || current == '\t') {
            current = ops->advance(context, true);
        } else if (current == '\\') {
            current = ops->advance(context, true);
            if (current == '\r') {
                if (ops->advance(context, true) != '\n') return CRYSTAL_SPACE_CONTINUATION_CR;
            } else if (current != '\n') {
                return CRYSTAL_SPACE_UNKNOWN;
            }
            current = ops->advance(context, true);
            ops->newline(context, true);
        } else {
            return CRYSTAL_SPACE_DONE;
        }
    }
}

CrystalSpaceResult crystal_scan_newlines(uint32_t current, const CrystalSpaceOps* ops, void* context) {
    while (current == '\n' || current == '\r') {
        if (current == '\r' && ops->advance(context, false) != '\n') return CRYSTAL_SPACE_BARE_CR;
        current = ops->advance(context, false);
        ops->newline(context, false);
    }
    return CRYSTAL_SPACE_DONE;
}

static int hex_value(uint32_t c) {
    if (c >= '0' && c <= '9') return (int)(c - '0');
    if (c >= 'a' && c <= 'f') return (int)(c - 'a') + 10;
    if (c >= 'A' && c <= 'F') return (int)(c - 'A') + 10;
    return -1;
}

const char* crystal_hex_escape(CrystalEscapeNext next, void* context, uint8_t* out) {
    int high = hex_value(next(context));
    if (high < 0) return "invalid hex escape";
    int low = hex_value(next(context));
    if (low < 0) return "invalid hex escape";
    *out = (uint8_t)((high << 4) | low);
    return NULL;
}

const char* crystal_unicode_escape(CrystalEscapeNext next, void* context, bool braced,
                                   bool allow_spaces, uint32_t* out) {
    const char* expected_hex = "expected hexadecimal character in unicode escape";
    size_t limit = braced ? 6 : 4;
    size_t digits = 0;
    uint32_t codepoint = 0;
    uint32_t c = 0;
    while (digits < limit) {
        c = next(context);
        if (braced && (c == '}' || (allow_spaces && c == ' '))) break;
        int digit = hex_value(c);
        if (digit < 0) return expected_hex;
        codepoint = 16 * codepoint + (uint32_t)digit;
        ++digits;
    }
    if (!digits) return expected_hex;
    if (codepoint > 0x10FFFF) return "invalid unicode codepoint (too large)";
    if (codepoint >= 0xD800 && codepoint <= 0xDFFF) return "invalid unicode codepoint (surrogate half)";
    if (braced && c != ' ' && c != '}' && next(context) != '}')
        return "expected '}' to close unicode escape";
    *out = codepoint;
    return NULL;
}

uint32_t crystal_closing_delimiter(uint32_t open) {
    switch (open) {
    case '<': return '>';
    case '(': return ')';
    case '[': return ']';
    case '{': return '}';
    default: return open;
    }
}

static bool percent_opener(uint32_t c) {
    return c == '(' || c == '[' || c == '{' || c == '<' || c == '|';
}

CrystalPercentToken crystal_percent_token(uint32_t current, uint32_t next) {
    CrystalPercentToken token = {CRYSTAL_TOK_OP_PERCENT, CRYSTAL_DELIMITER_STRING, false, true};
    if (current == '=') token.token = CRYSTAL_TOK_OP_PERCENT_EQ;
    else if (current == '}') token.token = CRYSTAL_TOK_OP_PERCENT_RCURLY;
    else if (percent_opener(current)) token.token = CRYSTAL_TOK_DELIMITER_START;
    else if (percent_opener(next)) {
        switch (current) {
        case 'i': token.token = CRYSTAL_TOK_SYMBOL_ARRAY_START; token.kind = CRYSTAL_DELIMITER_SYMBOL_ARRAY; break;
        case 'w': token.token = CRYSTAL_TOK_STRING_ARRAY_START; token.kind = CRYSTAL_DELIMITER_STRING_ARRAY; break;
        case 'q': token.token = CRYSTAL_TOK_DELIMITER_START; token.allow_escapes = false; break;
        case 'Q': token.token = CRYSTAL_TOK_DELIMITER_START; break;
        case 'r': token.token = CRYSTAL_TOK_DELIMITER_START; token.kind = CRYSTAL_DELIMITER_REGEX; break;
        case 'x': token.token = CRYSTAL_TOK_DELIMITER_START; token.kind = CRYSTAL_DELIMITER_COMMAND; break;
        default: return token;
        }
        token.prefixed = true;
    }
    return token;
}

unsigned crystal_regex_options(uint32_t current, CrystalEscapeNext next, void* context, uint32_t* bad_option) {
    unsigned options = 0;
    *bad_option = 0;
    for (;;) {
        switch (current) {
        case 'i': options |= CRYSTAL_REGEX_IGNORE_CASE; break;
        case 'm': options |= CRYSTAL_REGEX_MULTILINE; break;
        case 'x': options |= CRYSTAL_REGEX_EXTENDED; break;
        default:
            if ((current >= 'a' && current <= 'z') || (current >= 'A' && current <= 'Z')) *bad_option = current;
            return options;
        }
        current = next(context);
    }
}

bool crystal_heredoc_end(const char* end, size_t length, uint32_t current,
                         const CrystalHeredocOps* ops, void* context, int* indent) {
    while (current == ' ' || current == '\t') current = ops->advance(context);
    *indent = ops->column(context) - 1;
    if (!length || current == 0) return false;
    char encoded[4];
    size_t first = crystal_utf8_encode(current, encoded);
    if (first > length || memcmp(end, encoded, first) != 0) return false;

    for (size_t i = 0; i < length;) {
        uint32_t c;
        bool bad;
        int width = crystal_utf8_decode(end, length, i, &c, &bad);
        if (c != current) return false;
        current = ops->advance(context);
        i += (size_t)width;
    }
    if (current == '\n' || current == 0) return true;
    return current == '\r' && ops->peek(context) == '\n' && ops->advance(context) != 0;
}

static bool array_space(uint32_t c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\v' || c == '\f' || c == '\r';
}

bool crystal_scan_string_array(const char* source, uint32_t current, uint32_t nest, uint32_t end,
                                int* open_count, const CrystalStringArrayOps* ops, void* context) {
    int start = ops->position(context);
    int part_start = start;
    bool escaped = false;
    while (current != 0) {
        if (current == end) {
            if (!escaped) {
                if (*open_count == 0) break;
                --*open_count;
            }
        } else if (current == nest) {
            if (!escaped) ++*open_count;
        } else if (array_space(current)) {
            if (!escaped) break;
        } else if (escaped) {
            ops->emit(context, "\\", 1);
        }
        escaped = current == '\\';
        if (escaped) {
            int position = ops->position(context);
            ops->emit(context, source + part_start, (size_t)(position - part_start));
            part_start = position + 1;
        }
        current = ops->advance(context);
    }
    int position = ops->position(context);
    if (start == position) return false;
    ops->emit(context, source + part_start, (size_t)(position - part_start));
    return true;
}

CrystalStringPart crystal_string_part(uint32_t current, CrystalDelimiterKind kind, uint32_t nest, uint32_t end) {
    if (current == 0) return CRYSTAL_STRING_EOF;
    if (kind != CRYSTAL_DELIMITER_HEREDOC) {
        if (current == end) return CRYSTAL_STRING_CLOSE;
        if (current == nest) return CRYSTAL_STRING_NEST;
    }
    if (current == '\\') return CRYSTAL_STRING_ESCAPE;
    if (current == '#') return CRYSTAL_STRING_HASH;
    if (current == '\r' || current == '\n') return CRYSTAL_STRING_NEWLINE;
    return CRYSTAL_STRING_TEXT;
}

void crystal_scan_string_text(uint32_t current, CrystalDelimiterKind kind, uint32_t nest, uint32_t end,
                               CrystalEscapeNext next, void* context) {
    while (crystal_string_part(current, kind, nest, end) == CRYSTAL_STRING_TEXT) current = next(context);
}

bool crystal_regex_unescaped(uint32_t c) { return c == '/' || array_space(c); }

const char* crystal_simple_string_escape(uint32_t c) {
    switch (c) {
    case '#': return "#";
    case 'a': return "\a";
    case 'b': return "\b";
    case 'n': return "\n";
    case 'r': return "\r";
    case 't': return "\t";
    case 'v': return "\v";
    case 'f': return "\f";
    case 'e': return "\x1B";
    default: return NULL;
    }
}

static int advance_token(CrystalEscapeNext advance, void* context, CrystalTokenKind token) {
    advance(context);
    return token;
}

int crystal_fixed_operator(uint32_t current, CrystalEscapeNext advance, CrystalEscapeNext peek, void* context) {
    switch (current) {
    case '=':
        switch (advance(context)) {
            case '=':
                if (advance(context) == '=') {
                    return advance_token(advance, context, CRYSTAL_TOK_OP_EQ_EQ_EQ);
                } else {
                    return CRYSTAL_TOK_OP_EQ_EQ;
                }
            case '>': return advance_token(advance, context, CRYSTAL_TOK_OP_EQ_GT);
            case '~': return advance_token(advance, context, CRYSTAL_TOK_OP_EQ_TILDE);
            default: return CRYSTAL_TOK_OP_EQ;
        }
    case '!':
        switch (advance(context)) {
            case '=': return advance_token(advance, context, CRYSTAL_TOK_OP_BANG_EQ);
            case '~': return advance_token(advance, context, CRYSTAL_TOK_OP_BANG_TILDE);
            default: return CRYSTAL_TOK_OP_BANG;
        }
    case '<':
        switch (advance(context)) {
            case '=':
                if (advance(context) == '>') {
                    return advance_token(advance, context, CRYSTAL_TOK_OP_LT_EQ_GT);
                } else {
                    return CRYSTAL_TOK_OP_LT_EQ;
                }
            case '<':
                switch (advance(context)) {
                    case '=': return advance_token(advance, context, CRYSTAL_TOK_OP_LT_LT_EQ);
                    case '-': return CRYSTAL_OPERATOR_HEREDOC;
                    default: return CRYSTAL_TOK_OP_LT_LT;
                }
            default: return CRYSTAL_TOK_OP_LT;
        }
    case '>':
        switch (advance(context)) {
            case '=': return advance_token(advance, context, CRYSTAL_TOK_OP_GT_EQ);
            case '>':
                if (advance(context) == '=') {
                    return advance_token(advance, context, CRYSTAL_TOK_OP_GT_GT_EQ);
                } else {
                    return CRYSTAL_TOK_OP_GT_GT;
                }
            default: return CRYSTAL_TOK_OP_GT;
        }
    case '*':
        switch (advance(context)) {
            case '=': return advance_token(advance, context, CRYSTAL_TOK_OP_STAR_EQ);
            case '*':
                if (advance(context) == '=') {
                    return advance_token(advance, context, CRYSTAL_TOK_OP_STAR_STAR_EQ);
                } else {
                    return CRYSTAL_TOK_OP_STAR_STAR;
                }
            default: return CRYSTAL_TOK_OP_STAR;
        }
    case '(': return advance_token(advance, context, CRYSTAL_TOK_OP_LPAREN);
    case ')': return advance_token(advance, context, CRYSTAL_TOK_OP_RPAREN);
    case '{':
        switch (advance(context)) {
            case '%': return advance_token(advance, context, CRYSTAL_TOK_OP_LCURLY_PERCENT);
            case '{': return advance_token(advance, context, CRYSTAL_TOK_OP_LCURLY_LCURLY);
            default: return CRYSTAL_TOK_OP_LCURLY;
        }
    case '}': return advance_token(advance, context, CRYSTAL_TOK_OP_RCURLY);
    case '[':
        if (advance(context) == ']') {
            switch (advance(context)) {
                case '=': return advance_token(advance, context, CRYSTAL_TOK_OP_LSQUARE_RSQUARE_EQ);
                case '?': return advance_token(advance, context, CRYSTAL_TOK_OP_LSQUARE_RSQUARE_QUESTION);
                default: return CRYSTAL_TOK_OP_LSQUARE_RSQUARE;
            }
        } else {
            return CRYSTAL_TOK_OP_LSQUARE;
        }
    case ']': return advance_token(advance, context, CRYSTAL_TOK_OP_RSQUARE);
    case ',': return advance_token(advance, context, CRYSTAL_TOK_OP_COMMA);
    case '?': return advance_token(advance, context, CRYSTAL_TOK_OP_QUESTION);
    case '~': return advance_token(advance, context, CRYSTAL_TOK_OP_TILDE);
    case '.': {
        const uint32_t c = advance(context);
        if (c == '.') {
            if (advance(context) == '.') {
                return advance_token(advance, context, CRYSTAL_TOK_OP_PERIOD_PERIOD_PERIOD);
            } else {
                return CRYSTAL_TOK_OP_PERIOD_PERIOD;
            }
        } else if (c >= '0' && c <= '9') {
            return CRYSTAL_OPERATOR_LEADING_DOT;
        } else {
            return CRYSTAL_TOK_OP_PERIOD;
        }
    }
    case '&':
        switch (advance(context)) {
            case '&':
                if (advance(context) == '=') {
                    return advance_token(advance, context, CRYSTAL_TOK_OP_AMP_AMP_EQ);
                } else {
                    return CRYSTAL_TOK_OP_AMP_AMP;
                }
            case '=': return advance_token(advance, context, CRYSTAL_TOK_OP_AMP_EQ);
            case '+':
                if (advance(context) == '=') {
                    return advance_token(advance, context, CRYSTAL_TOK_OP_AMP_PLUS_EQ);
                } else {
                    return CRYSTAL_TOK_OP_AMP_PLUS;
                }
            case '-':
                // `&->` parses like `&(->...)`: only `&` for now.
                if (peek(context) == '>') {
                    return CRYSTAL_TOK_OP_AMP;
                } else if (advance(context) == '=') {
                    return advance_token(advance, context, CRYSTAL_TOK_OP_AMP_MINUS_EQ);
                } else {
                    return CRYSTAL_TOK_OP_AMP_MINUS;
                }
            case '*':
                switch (advance(context)) {
                    case '*': return advance_token(advance, context, CRYSTAL_TOK_OP_AMP_STAR_STAR);
                    case '=': return advance_token(advance, context, CRYSTAL_TOK_OP_AMP_STAR_EQ);
                    default: return CRYSTAL_TOK_OP_AMP_STAR;
                }
            default: return CRYSTAL_TOK_OP_AMP;
        }
    case '|':
        switch (advance(context)) {
            case '|':
                if (advance(context) == '=') {
                    return advance_token(advance, context, CRYSTAL_TOK_OP_BAR_BAR_EQ);
                } else {
                    return CRYSTAL_TOK_OP_BAR_BAR;
                }
            case '=': return advance_token(advance, context, CRYSTAL_TOK_OP_BAR_EQ);
            default: return CRYSTAL_TOK_OP_BAR;
        }
    case '^':
        if (advance(context) == '=') {
            return advance_token(advance, context, CRYSTAL_TOK_OP_CARET_EQ);
        } else {
            return CRYSTAL_TOK_OP_CARET;
        }
    default: return CRYSTAL_TOK_EOF_;
    }
}

int crystal_sign_operator(uint32_t sign, CrystalEscapeNext next, void* context) {
    const uint32_t current = next(context);
    if (current == '=') return advance_token(next, context, sign == '+' ? CRYSTAL_TOK_OP_PLUS_EQ : CRYSTAL_TOK_OP_MINUS_EQ);
    if (sign == '-' && current == '>') return advance_token(next, context, CRYSTAL_TOK_OP_MINUS_GT);
    if (current >= '0' && current <= '9') return CRYSTAL_OPERATOR_SIGNED_NUMBER;
    if (current == sign) return CRYSTAL_OPERATOR_POSTFIX_SIGN;
    return sign == '+' ? CRYSTAL_TOK_OP_PLUS : CRYSTAL_TOK_OP_MINUS;
}

int crystal_slash_operator(bool wants_name, bool slash_is_regex, bool wants_regex,
                           CrystalEscapeNext next, void* context) {
    uint32_t current = next(context);
    if ((wants_name || !slash_is_regex) && current == '/') {
        if (next(context) == '=') return advance_token(next, context, CRYSTAL_TOK_OP_SLASH_SLASH_EQ);
        return CRYSTAL_TOK_OP_SLASH_SLASH;
    }
    if (!slash_is_regex && current == '=') return advance_token(next, context, CRYSTAL_TOK_OP_SLASH_EQ);
    if (wants_name) return CRYSTAL_TOK_OP_SLASH;
    if (slash_is_regex || (wants_regex && current != 0 && !array_space(current))) return CRYSTAL_OPERATOR_REGEX;
    return CRYSTAL_TOK_OP_SLASH;
}

int crystal_colon_operator(bool wants_symbol, CrystalEscapeNext next, void* context) {
    if (next(context) == ':') return advance_token(next, context, CRYSTAL_TOK_OP_COLON_COLON);
    return wants_symbol ? CRYSTAL_OPERATOR_SYMBOL : CRYSTAL_TOK_OP_COLON;
}

static const char* advance_symbol(CrystalEscapeNext next, void* context, const char* spelling) {
    next(context);
    return spelling;
}

const char* crystal_operator_symbol(uint32_t c, CrystalEscapeNext next, void* context, bool* invalid) {
    *invalid = false;
    switch (c) {
    case '+': return advance_symbol(next, context, "+");
    case '-': return advance_symbol(next, context, "-");
    case '*':
        if (next(context) == '*') {
            return advance_symbol(next, context, "**");
        } else {
            return "*";
        }
    case '/':
        if (next(context) == '/') {
            return advance_symbol(next, context, "//");
        } else {
            return "/";
        }
    case '=':
        switch (next(context)) {
            case '=':
                if (next(context) == '=') {
                    return advance_symbol(next, context, "===");
                } else {
                    return "==";
                }
            case '~': return advance_symbol(next, context, "=~");
            default: *invalid = true; return NULL;
        }
    case '!':
        switch (next(context)) {
            case '=': return advance_symbol(next, context, "!=");
            case '~': return advance_symbol(next, context, "!~");
            default: return "!";
        }
    case '<':
        switch (next(context)) {
            case '=':
                if (next(context) == '>') {
                    return advance_symbol(next, context, "<=>");
                } else {
                    return "<=";
                }
            case '<': return advance_symbol(next, context, "<<");
            default: return "<";
        }
    case '>':
        switch (next(context)) {
            case '=': return advance_symbol(next, context, ">=");
            case '>': return advance_symbol(next, context, ">>");
            default: return ">";
        }
    case '&':
        switch (next(context)) {
            case '+': return advance_symbol(next, context, "&+");
            case '-': return advance_symbol(next, context, "&-");
            case '*':
                if (next(context) == '*') {
                    return advance_symbol(next, context, "&**");
                } else {
                    return "&*";
                }
            default: return "&";
        }
    case '|': return advance_symbol(next, context, "|");
    case '^': return advance_symbol(next, context, "^");
    case '~': return advance_symbol(next, context, "~");
    case '%': return advance_symbol(next, context, "%");
    case '[':
        if (next(context) == ']') {
            switch (next(context)) {
                case '=': return advance_symbol(next, context, "[]=");
                case '?': return advance_symbol(next, context, "[]?");
                default: return "[]";
            }
        }
        *invalid = true;
        return NULL;
    default: return NULL;
    }
}

uint32_t crystal_ident_run(uint32_t current, CrystalEscapeNext next, void* context) {
    while (crystal_ident_part(current)) current = next(context);
    return current;
}

bool crystal_ident_suffix(uint32_t current, uint32_t next, bool symbol) {
    if (symbol && current == '?') return true;
    return (current == '?' || current == '!' || (symbol && current == '=')) && next != '=';
}

CrystalCommentAction crystal_comment_action(bool doc_enabled, bool doc_position, bool comments_enabled) {
    if (doc_enabled && doc_position) return CRYSTAL_COMMENT_DOC;
    return comments_enabled ? CRYSTAL_COMMENT_TOKEN : CRYSTAL_COMMENT_SKIP;
}

size_t crystal_comment_line_length(const char* text, size_t length) {
    if (!length) return 0;
    const char* end = memchr(text, '\n', length);
    return end ? (size_t)(end - text) : length;
}

uint32_t crystal_scan_to_char(uint32_t current, uint32_t stop, CrystalEscapeNext next, void* context) {
    while (current != stop && current != 0) current = next(context);
    return current;
}

bool crystal_scan_location_number(uint32_t current, uint32_t delimiter, CrystalEscapeNext next,
                                   void* context, int* value) {
    unsigned number = 0;
    while (current >= '0' && current <= '9') {
        number = 10 * number + (current - '0');
        current = next(context);
    }
    if (current != delimiter) return false;
    next(context);
    *value = (int)number;
    return true;
}

static bool macro_sequence(CrystalEscapeNext next, void* context, const char* suffix) {
    for (; *suffix; ++suffix) {
        if (next(context) != (unsigned char)*suffix) return false;
    }
    return true;
}

static bool macro_keyword_end(CrystalEscapeNext next, CrystalEscapeNext peek, void* context) {
    uint32_t after = peek(context);
    if (crystal_ident_part_or_end(after) || after == ':') return false;
    next(context);
    return true;
}

CrystalMacroKeyword crystal_macro_keyword(uint32_t current, bool beginning_of_line,
                                           CrystalEscapeNext next, CrystalEscapeNext peek, void* context) {
    switch (current) {
        case 'a':
            switch (next(context)) {
                case 'b':
                    if (macro_sequence(next, context, "stract") && array_space(next(context))) {
                        switch (next(context)) {
                            case 'd':
                                if (macro_sequence(next, context, "ef") && macro_keyword_end(next, peek, context)) return CRYSTAL_MACRO_KEYWORD_ABSTRACT_DEF;
                                return CRYSTAL_MACRO_KEYWORD_NONE;
                            case 'c':
                                if (macro_sequence(next, context, "lass") && macro_keyword_end(next, peek, context)) return CRYSTAL_MACRO_KEYWORD_BLOCK;
                                return CRYSTAL_MACRO_KEYWORD_NONE;
                            case 's':
                                if (macro_sequence(next, context, "truct") && macro_keyword_end(next, peek, context)) return CRYSTAL_MACRO_KEYWORD_BLOCK;
                                return CRYSTAL_MACRO_KEYWORD_NONE;
                            default: return CRYSTAL_MACRO_KEYWORD_NONE;
                        }
                    }
                    return CRYSTAL_MACRO_KEYWORD_NONE;
                case 'n':
                    if (macro_sequence(next, context, "notation") && macro_keyword_end(next, peek, context)) return CRYSTAL_MACRO_KEYWORD_BLOCK;
                    return CRYSTAL_MACRO_KEYWORD_NONE;
                default: return CRYSTAL_MACRO_KEYWORD_NONE;
            }
        case 'b':
            if (macro_sequence(next, context, "egin") && macro_keyword_end(next, peek, context)) return CRYSTAL_MACRO_KEYWORD_BLOCK;
            return CRYSTAL_MACRO_KEYWORD_NONE;
        case 'c':
            switch (next(context)) {
                case 'a':
                    if (macro_sequence(next, context, "se") && macro_keyword_end(next, peek, context)) return CRYSTAL_MACRO_KEYWORD_BLOCK;
                    return CRYSTAL_MACRO_KEYWORD_NONE;
                case 'l':
                    if (macro_sequence(next, context, "ass") && macro_keyword_end(next, peek, context)) return CRYSTAL_MACRO_KEYWORD_BLOCK;
                    return CRYSTAL_MACRO_KEYWORD_NONE;
                default: return CRYSTAL_MACRO_KEYWORD_NONE;
            }
        case 'd':
            switch (next(context)) {
                case 'o':
                    if (macro_keyword_end(next, peek, context)) return CRYSTAL_MACRO_KEYWORD_BLOCK;
                    return CRYSTAL_MACRO_KEYWORD_NONE;
                case 'e':
                    if (next(context) == 'f' && macro_keyword_end(next, peek, context)) return CRYSTAL_MACRO_KEYWORD_BLOCK;
                    return CRYSTAL_MACRO_KEYWORD_NONE;
                default: return CRYSTAL_MACRO_KEYWORD_NONE;
            }
        case 'f':
            if (macro_sequence(next, context, "un") && macro_keyword_end(next, peek, context)) return CRYSTAL_MACRO_KEYWORD_BLOCK;
            return CRYSTAL_MACRO_KEYWORD_NONE;
        case 'i':
            if (beginning_of_line && next(context) == 'f' && macro_keyword_end(next, peek, context)) return CRYSTAL_MACRO_KEYWORD_BLOCK;
            return CRYSTAL_MACRO_KEYWORD_NONE;
        case 'l':
            if (macro_sequence(next, context, "ib") && macro_keyword_end(next, peek, context)) return CRYSTAL_MACRO_KEYWORD_BLOCK;
            return CRYSTAL_MACRO_KEYWORD_NONE;
        case 'm':
            switch (next(context)) {
                case 'a':
                    if (macro_sequence(next, context, "cro") && macro_keyword_end(next, peek, context)) return CRYSTAL_MACRO_KEYWORD_BLOCK;
                    return CRYSTAL_MACRO_KEYWORD_NONE;
                case 'o':
                    if (macro_sequence(next, context, "dule") && macro_keyword_end(next, peek, context)) return CRYSTAL_MACRO_KEYWORD_BLOCK;
                    return CRYSTAL_MACRO_KEYWORD_NONE;
                default: return CRYSTAL_MACRO_KEYWORD_NONE;
            }
        case 's':
            switch (next(context)) {
                case 'e':
                    if (macro_sequence(next, context, "lect") && !crystal_ident_part_or_end(peek(context)) && next(context)) return CRYSTAL_MACRO_KEYWORD_BLOCK;
                    return CRYSTAL_MACRO_KEYWORD_NONE;
                case 't':
                    if (macro_sequence(next, context, "ruct") && !crystal_ident_part_or_end(peek(context)) && next(context)) return CRYSTAL_MACRO_KEYWORD_BLOCK;
                    return CRYSTAL_MACRO_KEYWORD_NONE;
                default: return CRYSTAL_MACRO_KEYWORD_NONE;
            }
        case 'u':
            if (next(context) == 'n') {
                switch (next(context)) {
                    case 'i':
                        if (macro_sequence(next, context, "on") && macro_keyword_end(next, peek, context)) return CRYSTAL_MACRO_KEYWORD_BLOCK;
                        return CRYSTAL_MACRO_KEYWORD_NONE;
                    case 'l':
                        if (beginning_of_line && macro_sequence(next, context, "ess") && macro_keyword_end(next, peek, context)) return CRYSTAL_MACRO_KEYWORD_BLOCK;
                        return CRYSTAL_MACRO_KEYWORD_NONE;
                    case 't':
                        if (beginning_of_line && macro_sequence(next, context, "il") && macro_keyword_end(next, peek, context)) return CRYSTAL_MACRO_KEYWORD_BLOCK;
                        return CRYSTAL_MACRO_KEYWORD_NONE;
                    default: return CRYSTAL_MACRO_KEYWORD_NONE;
                }
            }
            return CRYSTAL_MACRO_KEYWORD_NONE;
        case 'w':
            if (beginning_of_line && macro_sequence(next, context, "hile") && macro_keyword_end(next, peek, context)) return CRYSTAL_MACRO_KEYWORD_BLOCK;
            return CRYSTAL_MACRO_KEYWORD_NONE;
        default: return CRYSTAL_MACRO_KEYWORD_NONE;
    }
}


void crystal_macro_lex_state_init(CrystalMacroLexState* state) {
    *state = (CrystalMacroLexState){.whitespace = true, .beginning_of_line = true};
}

void crystal_delimiter_init(CrystalDelimiterState* state, CrystalDelimiterKind kind,
                           uint32_t nest, uint32_t end, bool allow_escapes) {
    str_clear(&state->heredoc);
    *state = (CrystalDelimiterState){kind, nest, end, 0, 0, allow_escapes, state->heredoc};
}

void crystal_delimiter_copy(CrystalDelimiterState* target, const CrystalDelimiterState* source) {
    if (target == source) return;
    Str heredoc = target->heredoc;
    str_set(&heredoc, str_view(&source->heredoc));
    *target = *source;
    target->heredoc = heredoc;
}

void crystal_delimiter_move(CrystalDelimiterState* target, CrystalDelimiterState* source) {
    if (target == source) return;
    str_free(&target->heredoc);
    *target = *source;
    source->heredoc = (Str){0};
}

void crystal_delimiter_free(CrystalDelimiterState* state) {
    str_free(&state->heredoc);
}

void crystal_delimiter_array_free(CrystalDelimiterArray* array) {
    for (size_t i = 0; i < array->len; ++i) crystal_delimiter_free(&array->items[i]);
    array_free(array);
}

void crystal_delimiter_array_copy(CrystalDelimiterArray* target, const CrystalDelimiterArray* source) {
    if (target == source) return;
    for (size_t i = 0; i < target->len; ++i) crystal_delimiter_free(&target->items[i]);
    target->len = 0;
    for (size_t i = 0; i < source->len; ++i) crystal_delimiter_array_push(target, &source->items[i]);
}

void crystal_delimiter_array_push(CrystalDelimiterArray* array, const CrystalDelimiterState* delimiter) {
    CrystalDelimiterState copy = {0};
    crystal_delimiter_copy(&copy, delimiter);
    array_push(array, copy);
}

bool crystal_delimiter_array_take(CrystalDelimiterArray* array, bool front, CrystalDelimiterState* delimiter) {
    if (!array->len) return false;
    const size_t index = front ? 0 : array->len - 1;
    crystal_delimiter_move(delimiter, &array->items[index]);
    array_remove(array, index);
    return true;
}

void crystal_heredoc_queue_free(CrystalHeredocQueue* queue) {
    for (size_t i = 0; i < queue->len; ++i) crystal_delimiter_free(&queue->items[i].delimiter);
    array_free(queue);
}

void crystal_heredoc_queue_copy(CrystalHeredocQueue* target, const CrystalHeredocQueue* source) {
    if (target == source) return;
    crystal_heredoc_queue_free(target);
    for (size_t i = 0; i < source->len; ++i)
        crystal_heredoc_queue_push(target, &source->items[i].delimiter, source->items[i].item);
}

void crystal_heredoc_queue_push(CrystalHeredocQueue* queue, const CrystalDelimiterState* delimiter, void* item) {
    CrystalQueuedHeredoc entry = {.item = item};
    crystal_delimiter_copy(&entry.delimiter, delimiter);
    array_push(queue, entry);
}

void crystal_heredoc_queue_reverse(CrystalHeredocQueue* queue) {
    for (size_t i = 0; i < queue->len / 2; ++i) {
        const size_t j = queue->len - i - 1;
        const CrystalQueuedHeredoc entry = queue->items[i];
        queue->items[i] = queue->items[j];
        queue->items[j] = entry;
    }
}

bool crystal_heredoc_queue_take(CrystalHeredocQueue* queue, CrystalDelimiterState* delimiter, void** item) {
    if (!queue->len) return false;
    CrystalQueuedHeredoc* entry = &array_last(queue);
    crystal_delimiter_move(delimiter, &entry->delimiter);
    *item = entry->item;
    --queue->len;
    return true;
}

bool crystal_delimiter_matches(const CrystalDelimiterState* state, uint32_t character, bool opening) {
    return state->delimiter_kind != CRYSTAL_DELIMITER_HEREDOC &&
           character == (opening ? state->nest : state->end);
}

int crystal_macro_escaped_control(const CrystalMacroCursorOps* ops, void* context) {
    uint32_t c;
    do {
        c = ops->advance(context, true);
    } while (c == ' ' || (c >= '\t' && c <= '\r'));

    const char* suffix;
    int nesting;
    switch (c) {
        case 'e': suffix = "nd"; nesting = -1; break;
        case 'f': suffix = "or"; nesting = 1; break;
        case 'i': suffix = "f"; nesting = 1; break;
        case 'u': suffix = "nless"; nesting = 1; break;
        default: return 0;
    }
    for (; *suffix; ++suffix)
        if (ops->advance(context, false) != (unsigned char)*suffix) return 0;
    if (crystal_ident_part_or_end(ops->peek(context))) return 0;
    ops->advance(context, false);
    return nesting;
}

CrystalMacroCommentEnd crystal_macro_comment(uint32_t current, const CrystalMacroCursorOps* ops, void* context) {
    if (current == '#') current = ops->advance(context, false);
    for (;;) {
        if (current == '\n') return CRYSTAL_MACRO_COMMENT_LINE;
        if (current == '{' || (current == '\\' && ops->peek(context) == '{')) return CRYSTAL_MACRO_COMMENT_STOP;
        if (!current) return CRYSTAL_MACRO_COMMENT_EOF;
        current = ops->advance(context, false);
    }
}

bool crystal_macro_end_or_enum(int* nest, int control_nest, bool* whitespace, bool* beginning_of_line,
                              const CrystalMacroCursorOps* ops, void* context) {
    if (ops->advance(context, false) != 'n') {
        *whitespace = false;
        *beginning_of_line = false;
        return false;
    }

    *beginning_of_line = false;
    const uint32_t c = ops->advance(context, false);
    if (c == 'd' && *whitespace) {
        const uint32_t next = ops->peek(context);
        if (!crystal_ident_part_or_end(next) && next != ':') {
            if (*nest == 0 && control_nest == 0) return true;
            --*nest;
            *whitespace = false;
            ops->advance(context, false);
        }
    } else if (c == 'u' && *whitespace && ops->advance(context, false) == 'm' &&
               !crystal_ident_part_or_end(ops->advance(context, false))) {
        ++*nest;
        *whitespace = true;
    }
    return false;
}

bool crystal_macro_body_stops(uint32_t current, bool whitespace, bool delimiter,
                              const CrystalMacroCursorOps* ops, void* context) {
    if (current == '{' || !current) return true;
    if (current == '\\') {
        const uint32_t next = ops->peek(context);
        if (next == '{' || next == '%') return true;
    }
    return whitespace && !delimiter && current == 'e';
}

static bool macro_space(uint32_t character) {
    return character == ' ' || (character >= '\t' && character <= '\r');
}

void crystal_macro_plain_char(CrystalMacroLexState* state, CrystalDelimiterState* delimiter,
                              uint32_t current, const CrystalMacroCursorOps* ops, void* context) {
    if (state->has_delimiter_state) {
        if (crystal_delimiter_matches(delimiter, current, true)) {
            ++delimiter->open_count;
        } else if (crystal_delimiter_matches(delimiter, current, false)) {
            if (--delimiter->open_count == 0) state->has_delimiter_state = false;
        }
    }
    if (current == '=' && macro_space(ops->peek(context))) {
        state->whitespace = false;
        state->beginning_of_line = true;
    } else {
        state->whitespace = macro_space(current) || current == ';' || current == '(' || current == '[' ||
                            current == '{';
        if (!state->whitespace) state->beginning_of_line = false;
    }
}

bool crystal_macro_close_brace(CrystalMacroLexState* state, CrystalDelimiterState* delimiter, int* braces) {
    if (state->has_delimiter_state && crystal_delimiter_matches(delimiter, '}', false)) {
        if (--delimiter->open_count == 0) state->has_delimiter_state = false;
    } else if (*braces > 0) {
        if (--*braces == 0) {
            state->has_delimiter_state = true;
            return true;
        }
    }
    return false;
}

uint32_t crystal_macro_backslash(CrystalMacroLexState* state, const CrystalDelimiterState* delimiter,
                                 const CrystalMacroCursorOps* ops, void* context) {
    uint32_t next = ops->advance(context, false);
    if (state->has_delimiter_state && (crystal_delimiter_matches(delimiter, next, false) || next == '\\'))
        next = ops->advance(context, false);
    state->whitespace = false;
    return next;
}

void crystal_macro_quote(CrystalMacroLexState* state, CrystalDelimiterState* delimiter, uint32_t quote) {
    if (state->has_delimiter_state) {
        if (crystal_delimiter_matches(delimiter, quote, false)) state->has_delimiter_state = false;
    } else {
        crystal_delimiter_init(delimiter, CRYSTAL_DELIMITER_STRING, quote, quote, true);
        state->has_delimiter_state = true;
    }
    state->whitespace = false;
}

CrystalMacroPercent crystal_macro_percent(CrystalMacroLexState* state, uint32_t next) {
    if (next == '(' || next == '[' || next == '<' || next == '{' || next == '|')
        return CRYSTAL_MACRO_PERCENT_DELIMITER;
    state->whitespace = false;
    return !state->has_delimiter_state && crystal_ident_start(next) ? CRYSTAL_MACRO_PERCENT_VAR
                                                                   : CRYSTAL_MACRO_PERCENT_TEXT;
}

void crystal_macro_scan_body(CrystalMacroLexState* state, CrystalDelimiterState* delimiter, int* braces,
                             const CrystalMacroBodyScanOps* ops, void* context) {
    const CrystalMacroCursorOps* cursor = &ops->cursor;
    uint32_t c = ops->current(context);
    while (!crystal_macro_body_stops(c, state->whitespace, state->has_delimiter_state, cursor, context)) {
        switch (c) {
            case '\n':
                ops->line(context);
                state->whitespace = true;
                state->beginning_of_line = true;
                c = cursor->advance(context, false);
                if (!state->has_delimiter_state && state->has_heredocs && ops->take_heredoc(context))
                    state->has_delimiter_state = true;
                if (state->has_delimiter_state && delimiter->delimiter_kind == CRYSTAL_DELIMITER_HEREDOC &&
                    ops->end_heredoc(context)) {
                    c = ops->current(context);
                    state->has_delimiter_state = state->has_heredocs && ops->take_heredoc(context);
                }
                continue;
            case '\\':
                c = crystal_macro_backslash(state, delimiter, cursor, context);
                continue;
            case '\'':
            case '"':
                crystal_macro_quote(state, delimiter, c);
                break;
            case '%': {
                const uint32_t next = cursor->peek(context);
                const CrystalMacroPercent action = crystal_macro_percent(state, next);
                if (action == CRYSTAL_MACRO_PERCENT_VAR) return;
                if (action == CRYSTAL_MACRO_PERCENT_DELIMITER) {
                    cursor->advance(context, false);
                    crystal_delimiter_init(delimiter, CRYSTAL_DELIMITER_STRING, next,
                                           crystal_closing_delimiter(next), true);
                    delimiter->open_count = 1;
                    state->has_delimiter_state = true;
                }
                break;
            }
            case '#':
                if (!state->has_delimiter_state) return;
                if (cursor->peek(context) == '{') {
                    cursor->advance(context, false);
                    ++*braces;
                    ops->interpolation(context, true);
                    state->has_delimiter_state = false;
                }
                state->whitespace = false;
                break;
            case '}':
                if (crystal_macro_close_brace(state, delimiter, braces)) ops->interpolation(context, false);
                break;
            case '<':
                if (!state->has_delimiter_state && ops->start_heredoc(context)) {
                    state->has_heredocs = true;
                    c = ops->current(context);
                    continue;
                }
                break;
            default: {
                const bool keyword_position = !state->has_delimiter_state && state->whitespace;
                if (keyword_position && c == 'y' && ops->match_yield(context)) {
                    state->yields = true;
                    state->whitespace = true;
                    state->beginning_of_line = false;
                    break;
                }
                if (keyword_position) {
                    const CrystalMacroKeyword keyword = ops->keyword(context, state->beginning_of_line);
                    if (keyword != CRYSTAL_MACRO_KEYWORD_NONE) {
                        if (keyword != CRYSTAL_MACRO_KEYWORD_ABSTRACT_DEF) ++state->nest;
                        state->whitespace = true;
                        state->beginning_of_line = false;
                        c = ops->current(context);
                        continue;
                    }
                }
                crystal_macro_plain_char(state, delimiter, ops->current(context), cursor, context);
                break;
            }
        }
        c = cursor->advance(context, false);
    }
}

CrystalMacroToken crystal_macro_scan_token(CrystalMacroLexState* state, CrystalDelimiterState* delimiter,
    int* braces, const CrystalMacroBodyScanOps* ops, void* context) {
    const CrystalMacroCursorOps* cursor = &ops->cursor;
    CrystalMacroToken token = {CRYSTAL_TOK_MACRO_LITERAL, ops->position(context), false, false};
    uint32_t current = ops->current(context);
    if (!current) {
        token.kind = CRYSTAL_TOK_EOF_;
        return token;
    }
    if (current == '\\') {
        const uint32_t next = cursor->peek(context);
        if (next == '{' || next == '%') {
            state->beginning_of_line = false;
            cursor->advance(context, false);
            if (next == '%') {
                cursor->advance(context, false);
                token.escaped_percent = true;
            } else {
                token.start = ops->position(context);
                if (cursor->advance(context, false) == '%')
                    state->nest += crystal_macro_escaped_control(cursor, context);
            }
            return token;
        }
    }
    if (current == '{') {
        current = cursor->advance(context, false);
        if (current == '{' || current == '%') {
            state->beginning_of_line = false;
            token.kind = current == '{' ? CRYSTAL_TOK_MACRO_EXPRESSION_START : CRYSTAL_TOK_MACRO_CONTROL_START;
            cursor->advance(context, false);
            return token;
        }
        if (*braces > 0) ++*braces;
    }

    if (state->comment || (!state->has_delimiter_state && current == '#')) {
        state->comment = true;
        const CrystalMacroCommentEnd end = crystal_macro_comment(current, cursor, context);
        if (end == CRYSTAL_MACRO_COMMENT_EOF) token.unterminated = true;
        if (end == CRYSTAL_MACRO_COMMENT_LINE) {
            state->comment = false;
            state->beginning_of_line = true;
            state->whitespace = true;
            cursor->advance(context, false);
            ops->comment_line(context);
        }
        return token;
    }

    if (!state->has_delimiter_state && current == '%' && crystal_ident_start(cursor->peek(context))) {
        current = cursor->advance(context, false);
        const CrystalPercentToken match = crystal_percent_token(current, cursor->peek(context));
        if (!match.prefixed) {
            token.start = ops->position(context);
            while (crystal_ident_part(current)) current = cursor->advance(context, false);
            state->beginning_of_line = false;
            token.kind = CRYSTAL_TOK_MACRO_VAR;
            return token;
        }
        const uint32_t open = cursor->advance(context, false);
        crystal_delimiter_init(delimiter, match.kind, open, crystal_closing_delimiter(open), true);
        delimiter->open_count = 1;
        state->has_delimiter_state = true;
        current = cursor->advance(context, false);
    }

    if (!state->has_delimiter_state && current == 'e' &&
        crystal_macro_end_or_enum(&state->nest, state->control_nest, &state->whitespace,
                                  &state->beginning_of_line, cursor, context)) {
        cursor->advance(context, false);
        token.kind = CRYSTAL_TOK_MACRO_END;
        return token;
    }
    crystal_macro_scan_body(state, delimiter, braces, ops, context);
    return token;
}

const char* crystal_heredoc_start(bool probe, uint32_t current, const CrystalMacroCursorOps* cursor,
                                 int (*position)(const void* context), void* context, CrystalHeredocStart* result) {
    if (probe && (current != '<' || cursor->advance(context, false) != '<' ||
                  cursor->advance(context, false) != '-')) return "expected heredoc opener";
    current = cursor->advance(context, false);
    const bool quoted = current == '\'';
    if (quoted) current = cursor->advance(context, false);
    if (!crystal_ident_part(current)) return "heredoc identifier starts with invalid character";
    result->start = position(context);
    result->escapes = !quoted;
    for (;;) {
        current = cursor->advance(context, false);
        if (current == '\r') {
            if (cursor->peek(context) != '\n') return "expecting '\\n' after '\\r'";
            result->end = position(context);
            cursor->advance(context, false);
            break;
        }
        if (current == '\n') {
            result->end = position(context);
            break;
        }
        if (crystal_ident_part(current)) continue;
        if (!current) return "Unexpected EOF on heredoc identifier";
        if (!quoted) {
            result->end = position(context);
            break;
        }
        if (current == '\'') {
            result->end = position(context);
            if (!cursor->advance(context, false) && !probe) return "Unexpected EOF on heredoc identifier";
            return NULL;
        }
    }
    return quoted ? "expecting closing single quote" : NULL;
}

const char* crystal_octal_escape(uint32_t first, CrystalEscapeNext next, CrystalEscapeNext peek,
                                 void* context, uint8_t* out) {
    uint32_t value = first - '0';
    for (int i = 0; i < 3; ++i) {
        const uint32_t digit = peek(context);
        if (digit < '0' || digit >= '8') break;
        value = value * 8u + (next(context) - '0');
    }
    if (value >= 256u) return "octal value too big";
    *out = (uint8_t)value;
    return NULL;
}

const char* crystal_char_unicode_escape(CrystalEscapeNext next, CrystalEscapeNext peek, void* context,
                                        uint32_t* out) {
    const bool braced = peek(context) == '{';
    if (braced) next(context);
    return crystal_unicode_escape(next, context, braced, false, out);
}

const char* crystal_string_unicode_escape(CrystalEscapeNext next, CrystalEscapeNext peek, CrystalEscapeNext current,
                                          void* context, CrystalTextSink emit, void* output) {
    const bool braced = peek(context) == '{';
    if (braced) next(context);
    do {
        uint32_t codepoint;
        const char* error = crystal_unicode_escape(next, context, braced, braced, &codepoint);
        if (error) return error;
        char encoded[4];
        const size_t length = crystal_utf8_encode(codepoint, encoded);
        emit(output, encoded, length);
    } while (braced && current(context) == ' ');
    return NULL;
}

const char* crystal_quoted_symbol(const CrystalLiteralEscapeOps* ops, void* context,
                                  CrystalTextSink emit, void* output, bool* unterminated) {
    *unterminated = false;
    for (;;) {
        uint32_t c = ops->next(context);
        if (c == '"') return NULL;
        if (c == '\\') {
            c = ops->next(context);
            const char* simple = crystal_simple_string_escape(c);
            if (simple) {
                emit(output, simple, 1);
                continue;
            }
            if (c == 'u') {
                const char* error = crystal_string_unicode_escape(ops->next, ops->peek, ops->current,
                                                                 context, emit, output);
                if (error) return error;
                continue;
            }
            if (c == 'x' || (c >= '0' && c <= '7')) {
                uint8_t value;
                const char* error = c == 'x' ? crystal_hex_escape(ops->next, context, &value)
                    : crystal_octal_escape(c, ops->next, ops->peek, context, &value);
                if (error) return error;
                const char byte = (char)value;
                emit(output, &byte, 1);
                continue;
            }
            if (c == '\n') ops->line(context);
        }
        if (!c) {
            *unterminated = true;
            return "unterminated quoted symbol";
        }
        char bytes[4];
        const size_t size = crystal_utf8_encode(c, bytes);
        emit(output, bytes, size);
    }
}

CrystalCharLiteral crystal_char_literal(CrystalEscapeNext next, CrystalEscapeNext peek, void* context) {
    CrystalCharLiteral literal = {0};
    uint32_t c = next(context);
    if (c == '\\') {
        c = next(context);
        const char* simple = crystal_simple_string_escape(c);
        if (simple && c != '#') literal.value = (unsigned char)simple[0];
        else if (c == '\\' || c == '\'') literal.value = c;
        else if (c == 'u') {
            literal.error = crystal_char_unicode_escape(next, peek, context, &literal.value);
            if (literal.error) return literal;
        } else if (c != '0') {
            literal.at_open = true;
            if (!c) literal.error = "unterminated char literal";
            else literal.invalid_escape = c;
            return literal;
        }
    } else if (!c || c == '\'') {
        literal.error = c ? "invalid empty char literal (did you mean '\\''?)" : "unterminated char literal";
        literal.at_open = true;
        return literal;
    } else {
        literal.value = c;
    }
    if (next(context) != '\'') {
        literal.error = "unterminated char literal, use double quotes for strings";
        literal.at_open = true;
        return literal;
    }
    next(context);
    return literal;
}

static void emit_escape_codepoint(uint32_t character, CrystalTextSink emit, void* output) {
    char bytes[4];
    const size_t size = crystal_utf8_encode(character, bytes);
    emit(output, bytes, size);
}

CrystalStringEscape crystal_string_escape(const CrystalDelimiterState* delimiter, const CrystalLiteralEscapeOps* ops,
                                          void* context, CrystalTextSink emit, void* output) {
    CrystalStringEscape result = {0};
    if (!delimiter->allow_escapes) {
        emit_escape_codepoint(ops->current(context), emit, output);
        ops->next(context);
        return result;
    }

    const uint32_t c = ops->next(context);
    if (!c) {
        result.unterminated = true;
        return result;
    }
    if (delimiter->delimiter_kind == CRYSTAL_DELIMITER_REGEX) {
        ops->next(context);
        if (!crystal_regex_unescaped(c)) emit(output, "\\", 1);
        emit_escape_codepoint(c, emit, output);
        return result;
    }

    const char* simple = crystal_simple_string_escape(c);
    if (c == '\\' || crystal_delimiter_matches(delimiter, c, false) ||
        crystal_delimiter_matches(delimiter, c, true)) {
        emit_escape_codepoint(c, emit, output);
    } else if (simple) {
        emit(output, simple, 1);
    } else if (c == 'u') {
        result.error = crystal_string_unicode_escape(ops->next, ops->peek, ops->current, context, emit, output);
    } else if (c == 'x' || (c >= '0' && c <= '7')) {
        uint8_t value;
        result.error = c == 'x' ? crystal_hex_escape(ops->next, context, &value)
            : crystal_octal_escape(c, ops->next, ops->peek, context, &value);
        if (!result.error) {
            const char byte = (char)value;
            emit(output, &byte, 1);
        }
    } else if (c == '\r' || c == '\n') {
        if (c == '\r' && ops->next(context) != '\n') {
            result.error = "expecting '\\n' after '\\r'";
            return result;
        }
        ops->line(context);
        for (;;) {
            const uint32_t next = ops->next(context);
            if (!next) {
                result.unterminated = true;
                return result;
            }
            if (next == '\n') ops->line(context);
            else if (!macro_space(next)) break;
        }
        result.continuation = true;
        return result;
    } else {
        emit_escape_codepoint(c, emit, output);
        result.invalid_escape = true;
    }
    if (!result.error) ops->next(context);
    return result;
}

CrystalStringToken crystal_scan_string_token(const CrystalDelimiterState* delimiter, bool was_newline,
    const CrystalStringTokenOps* ops, void* context, CrystalTextSink emit, void* output) {
    CrystalStringToken result = {.kind = CRYSTAL_TOK_STRING};
    const CrystalLiteralEscapeOps* escape = &ops->escape;
    const bool heredoc = delimiter->delimiter_kind == CRYSTAL_DELIMITER_HEREDOC;
    if (was_newline && heredoc && ops->heredoc_end(context)) {
        result.kind = CRYSTAL_TOK_DELIMITER_END;
        return result;
    }

    const uint32_t current = escape->current(context);
    switch (crystal_string_part(current, delimiter->delimiter_kind, delimiter->nest, delimiter->end)) {
        case CRYSTAL_STRING_EOF:
            result.escape.unterminated = true;
            return result;
        case CRYSTAL_STRING_CLOSE:
            escape->next(context);
            if (delimiter->open_count == 0) result.kind = CRYSTAL_TOK_DELIMITER_END;
            else {
                emit_escape_codepoint(delimiter->end, emit, output);
                result.nesting_delta = -1;
            }
            return result;
        case CRYSTAL_STRING_NEST:
            escape->next(context);
            emit_escape_codepoint(delimiter->nest, emit, output);
            result.nesting_delta = 1;
            return result;
        case CRYSTAL_STRING_ESCAPE:
            result.escape = crystal_string_escape(delimiter, escape, context, emit, output);
            return result;
        case CRYSTAL_STRING_HASH:
            if (delimiter->allow_escapes && escape->peek(context) == '{') {
                escape->next(context);
                result.kind = CRYSTAL_TOK_INTERPOLATION_START;
            } else {
                emit(output, "#", 1);
            }
            escape->next(context);
            return result;
        case CRYSTAL_STRING_NEWLINE:
            if (current == '\r' && escape->next(context) != '\n') {
                result.escape.error = "expecting '\\n' after '\\r'";
                return result;
            }
            escape->next(context);
            ops->newline(context);
            if (!heredoc) {
                emit(output, current == '\r' ? "\r\n" : "\n", current == '\r' ? 2 : 1);
                return result;
            }
            if (ops->heredoc_end(context)) {
                result.kind = CRYSTAL_TOK_DELIMITER_END;
                return result;
            }
            break;
        case CRYSTAL_STRING_TEXT:
            break;
    }
    crystal_scan_string_text(escape->current(context), delimiter->delimiter_kind, delimiter->nest,
                            delimiter->end, escape->next, context);
    result.source_text = true;
    return result;
}

bool crystal_comment_doc_position(CrystalTokenKind previous, bool was_doc) {
    return previous == CRYSTAL_TOK_NEWLINE || previous == CRYSTAL_TOK_EOF_ ||
           (previous == CRYSTAL_TOK_SPACE && was_doc);
}

bool crystal_scan_comments(bool docs, bool doc_position, bool comments, const CrystalLexCommentOps* ops, void* context) {
    while (ops->current(context) == '#') {
        const int start = ops->position(context);
        if (ops->pragma(context)) continue;
        if (ops->capture) ops->capture(context, start);
        switch (crystal_comment_action(docs, doc_position, comments)) {
            case CRYSTAL_COMMENT_DOC: ops->doc(context); break;
            case CRYSTAL_COMMENT_SKIP: ops->skip(context); break;
            case CRYSTAL_COMMENT_TOKEN:
                ops->comment(context, start);
                return true;
        }
    }
    return false;
}

CrystalLexDispatch crystal_lex_dispatch(uint32_t current) {
    switch (current) {
        case 0: return CRYSTAL_LEX_EOF;
        case ' ':
        case '\t': return CRYSTAL_LEX_SPACE;
        case '\\': return CRYSTAL_LEX_CONTINUATION;
        case '\n': return CRYSTAL_LEX_NEWLINE;
        case '\r': return CRYSTAL_LEX_CR;
        case '=': case '!': case '<': case '>': case '*': case '(': case ')': case '{': case '}':
        case '[': case ']': case ',': case '?': case '~': case '.': case '&': case '|': case '^':
            return CRYSTAL_LEX_FIXED;
        case '+':
        case '-': return CRYSTAL_LEX_SIGN;
        case '/': return CRYSTAL_LEX_SLASH;
        case '%': return CRYSTAL_LEX_PERCENT;
        case ';': return CRYSTAL_LEX_SEMICOLON;
        case ':': return CRYSTAL_LEX_COLON;
        case '\'': return CRYSTAL_LEX_CHAR;
        case '`': return CRYSTAL_LEX_BACKTICK;
        case '"': return CRYSTAL_LEX_STRING;
        case '@': return CRYSTAL_LEX_AT;
        case '$': return CRYSTAL_LEX_DOLLAR;
        default: break;
    }
    if (current >= '0' && current <= '9') return CRYSTAL_LEX_NUMBER;
    if (current == '_' || (current >= 'a' && current <= 'z')) return CRYSTAL_LEX_KEYWORD_OR_IDENT;
    if (crystal_ident_uppercase(current)) return CRYSTAL_LEX_CONST;
    return crystal_ident_start(current) ? CRYSTAL_LEX_IDENT : CRYSTAL_LEX_UNKNOWN;
}

CrystalSigilToken crystal_scan_sigil(uint32_t sigil, int start, CrystalEscapeNext next,
                                     int (*position)(void* context), void* context) {
    uint32_t c = next(context);
    CrystalSigilToken token = {.value_start = start};
    if (sigil == '@') {
        if (c == '[') {
            token.kind = CRYSTAL_TOK_OP_AT_LSQUARE;
            next(context);
            return token;
        }
        if (c == '@') {
            token.kind = CRYSTAL_TOK_CLASS_VAR;
            c = next(context);
        } else {
            token.kind = CRYSTAL_TOK_INSTANCE_VAR;
        }
    } else {
        if (c == '~' || c == '?') {
            token.kind = c == '~' ? CRYSTAL_TOK_OP_DOLLAR_TILDE : CRYSTAL_TOK_OP_DOLLAR_QUESTION;
            next(context);
            return token;
        }
        if (c >= '0' && c <= '9') {
            token.kind = CRYSTAL_TOK_GLOBAL_MATCH_DATA_INDEX;
            token.value_start = position(context);
            token.has_value = true;
            if (c == '0') {
                next(context);
            } else {
                do {
                    c = next(context);
                } while (c >= '0' && c <= '9');
                if (c == '?') next(context);
            }
            return token;
        }
        token.kind = CRYSTAL_TOK_GLOBAL;
    }
    if (!crystal_ident_start(c)) {
        token.invalid = true;
        return token;
    }
    crystal_ident_run(next(context), next, context);
    token.has_value = true;
    return token;
}

CrystalLocPragma crystal_scan_loc_pragma(uint32_t current, const CrystalLocOps* ops, void* context) {
    CrystalLocPragma pragma = {0};
    if (current == '"') {
        current = ops->plain_next(context);
        const int filename = ops->position(context);
        if (crystal_scan_to_char(current, '"', ops->plain_next, context) == 0) {
            pragma.error = "unexpected end of file in loc pragma";
            return pragma;
        }
        ops->advance_column(context, ops->position(context) - filename + 7);
        if (ops->column_next(context) != ',') {
            pragma.error = "expected ',' in loc pragma after filename";
        } else if (!crystal_scan_location_number(ops->column_next(context), ',', ops->column_next,
                                                 context, &pragma.line)) {
            pragma.error = "expected digit or ',' in loc pragma for line number";
        } else if (!crystal_scan_location_number(ops->current(context), '>', ops->column_next,
                                                 context, &pragma.column)) {
            pragma.error = "expected digit or '>' in loc pragma for column_number number";
        }
        return pragma;
    }

    pragma.error = "expected #<loc:push>, #<loc:pop> or #<loc:\"...\">";
    if (current != 'p') return pragma;
    current = ops->plain_next(context);
    const char* suffix;
    int width;
    if (current == 'o') {
        pragma.action = CRYSTAL_LOC_POP;
        suffix = "p>";
        width = 10;
    } else if (current == 'u') {
        pragma.action = CRYSTAL_LOC_PUSH;
        suffix = "sh>";
        width = 11;
    } else {
        return pragma;
    }
    for (; *suffix; ++suffix)
        if (ops->plain_next(context) != (unsigned char)*suffix) return pragma;
    ops->plain_next(context);
    ops->advance_column(context, width);
    pragma.error = NULL;
    return pragma;
}

void crystal_lex_cursor_init(CrystalLexCursor* cursor) {
    *cursor = (CrystalLexCursor){
        .line_number = 1, .column_number = 1, .stacked_line_number_ = 1, .stacked_column_number_ = 1
    };
}

bool crystal_lex_decode(CrystalLexCursor* cursor, const char* source, size_t size, int position) {
    cursor->pos_ = position;
    bool bad;
    cursor->cur_width_ = crystal_utf8_decode(source, size, (size_t)position, &cursor->cur_, &bad);
    if (!cursor->cur_width_) cursor->cur_ = 0;
    return !bad;
}

uint32_t crystal_lex_peek(const CrystalLexCursor* cursor, const char* source, size_t size) {
    if (!cursor->cur_width_) return 0;
    uint32_t character;
    bool bad;
    const int width = crystal_utf8_decode(source, size, (size_t)cursor->pos_ + (size_t)cursor->cur_width_,
                                          &character, &bad);
    return width == 0 ? 0 : character;
}

int crystal_lex_previous(const CrystalLexCursor* cursor, const char* source) {
    int previous = cursor->pos_;
    if (previous == 0) return previous;
    --previous;
    while (previous > 0 && ((unsigned char)source[previous] & 0xC0u) == 0x80u) --previous;
    return previous;
}

void crystal_lex_column(CrystalLexCursor* cursor, int delta) {
    cursor->column_number += delta;
    if (cursor->stacked_) cursor->stacked_column_number_ += delta;
}

void crystal_lex_line(CrystalLexCursor* cursor, int column) {
    ++cursor->line_number;
    if (column >= 0) cursor->column_number = column;
    if (cursor->stacked_) {
        ++cursor->stacked_line_number_;
        if (column >= 0) cursor->stacked_column_number_ = column;
    }
}

bool crystal_lex_apply_location(CrystalLexCursor* cursor, CrystalLocPragma pragma) {
    switch (pragma.action) {
        case CRYSTAL_LOC_SET:
            cursor->line_number = pragma.line;
            cursor->column_number = pragma.column;
            return true;
        case CRYSTAL_LOC_POP:
            if (!cursor->stacked_) return false;
            cursor->stacked_ = false;
            cursor->line_number = cursor->stacked_line_number_;
            cursor->column_number = cursor->stacked_column_number_;
            return true;
        case CRYSTAL_LOC_PUSH:
            if (!cursor->stacked_) {
                cursor->stacked_ = true;
                cursor->stacked_line_number_ = cursor->line_number;
                cursor->stacked_column_number_ = cursor->column_number;
            }
            return true;
    }
    return false;
}

void crystal_token_text_copy(CrystalTokenText* target, const CrystalTokenText* source) {
    if (target == source) return;
    str_set(&target->str, str_view(&source->str));
    str_set(&target->doc, str_view(&source->doc));
    str_set(&target->raw, str_view(&source->raw));
}

void crystal_token_text_free(CrystalTokenText* text) {
    str_free(&text->str);
    str_free(&text->doc);
    str_free(&text->raw);
}

void crystal_token_reset(CrystalTokenMetadata* token, CrystalTokenText* text, CrystalTokenKind previous,
                         int line, int column) {
    str_clear(&text->str);
    token->line_number = line;
    token->column_number = column;
    token->has_location = false;
    token->passed_backslash_newline = false;
    if (previous != CRYSTAL_TOK_SPACE && previous != CRYSTAL_TOK_NEWLINE) {
        token->has_doc = false;
        str_clear(&text->doc);
    }
    token->invalid_escape = false;
}

void crystal_token_copy_value(CrystalTokenMetadata* target, CrystalTokenText* target_text,
                              const CrystalTokenMetadata* source, const CrystalTokenText* source_text) {
    if (target == source) return;
    str_set(&target_text->str, str_view(&source_text->str));
    str_set(&target_text->doc, str_view(&source_text->doc));
    target->ch = source->ch;
    target->line_number = source->line_number;
    target->column_number = source->column_number;
    target->has_doc = source->has_doc;
}

void crystal_lex_delimited_space(CrystalLexCursor* cursor, bool macro, CrystalEscapeNext next, void* context) {
    while (macro_space(cursor->cur_)) {
        const bool newline = cursor->cur_ == '\n';
        if (newline && macro) crystal_lex_line(cursor, 0);
        next(context);
        if (newline && !macro) crystal_lex_line(cursor, 1);
    }
}

void crystal_lex_skip_tokens(CrystalLexSkipMode mode, CrystalTokenKind current,
                             CrystalTokenKind (*next)(void* context), void* context) {
    while (current == CRYSTAL_TOK_SPACE || (mode != CRYSTAL_LEX_SKIP_SPACE && current == CRYSTAL_TOK_NEWLINE) ||
           (mode == CRYSTAL_LEX_SKIP_STATEMENT && current == CRYSTAL_TOK_OP_SEMICOLON))
        current = next(context);
}

CrystalQuoteToken crystal_scan_quote(uint32_t current, bool method_name, CrystalEscapeNext next,
                                     CrystalEscapeNext peek, void* context) {
    CrystalQuoteToken token = {.kind = CRYSTAL_TOK_DELIMITER_START, .escapes = true};
    if (current == '"') {
        token.delimiter = CRYSTAL_DELIMITER_STRING;
        token.open = token.close = '"';
        next(context);
    } else if (current == '`') {
        if (method_name) token.kind = CRYSTAL_TOK_OP_GRAVE;
        else {
            token.delimiter = CRYSTAL_DELIMITER_COMMAND;
            token.open = token.close = '`';
        }
        next(context);
    } else if (method_name) {
        token.kind = CRYSTAL_TOK_OP_PERCENT;
        next(context);
    } else {
        token.prefix = next(context);
        const CrystalPercentToken match = crystal_percent_token(token.prefix, peek(context));
        token.kind = match.token;
        token.delimiter = match.kind;
        token.escapes = match.allow_escapes;
        token.open = match.prefixed ? next(context) : token.prefix;
        token.close = crystal_closing_delimiter(token.open);
        if (token.kind != CRYSTAL_TOK_OP_PERCENT) next(context);
    }
    return token;
}

CrystalLexLineAction crystal_lex_line_token(CrystalLexCursor* cursor, CrystalEscapeNext next, void* context) {
    uint32_t character = cursor->cur_;
    if (character == ' ' || character == '\t') return CRYSTAL_LEX_LINE_SPACE;
    const bool continued = character == '\\';
    if (continued) character = next(context);
    if (character == '\r') {
        if (next(context) != '\n') return CRYSTAL_LEX_LINE_INVALID_CR;
    } else if (character != '\n') {
        return CRYSTAL_LEX_LINE_INVALID_ESCAPE;
    }
    if (continued) {
        crystal_lex_line(cursor, 0);
        return CRYSTAL_LEX_LINE_CONTINUED;
    }
    next(context);
    crystal_lex_line(cursor, 1);
    return CRYSTAL_LEX_LINE_BREAK;
}

CrystalIdentifierToken crystal_scan_identifier(CrystalLexDispatch dispatch, StrView source, CrystalLexCursor* cursor,
    CrystalEscapeNext next, CrystalEscapeNext peek, void* context) {
    const size_t start = (size_t)cursor->pos_;
    const bool keyword_candidate = dispatch == CRYSTAL_LEX_KEYWORD_OR_IDENT;
    const uint32_t first = keyword_candidate ? cursor->cur_ : next(context);
    crystal_ident_run(first, next, context);
    if (dispatch == CRYSTAL_LEX_CONST)
        return (CrystalIdentifierToken){CRYSTAL_TOK_CONST, CRYSTAL_KW_None, true, false};

    if (keyword_candidate) {
        const CrystalIdentMatch match = crystal_ident_match(source.ptr + start, (size_t)cursor->pos_ - start,
            cursor->cur_, cursor->cur_ == '?' ? peek(context) : 0);
        if (match.matched) {
            if (match.consume_question) next(context);
            const bool has_text = match.token == CRYSTAL_TOK_IDENT && match.keyword == CRYSTAL_KW_None;
            return (CrystalIdentifierToken){match.token, match.keyword, has_text, true};
        }
        crystal_ident_run(cursor->cur_, next, context);
    }

    if (crystal_ident_suffix(cursor->cur_, peek(context), false)) next(context);
    const bool keep_regex = keyword_candidate && crystal_ident_keyword_prefix(source.ptr, source.len, start);
    return (CrystalIdentifierToken){CRYSTAL_TOK_IDENT, CRYSTAL_KW_None, true, keep_regex};
}

CrystalOperatorToken crystal_scan_operator(CrystalLexDispatch dispatch, uint32_t current, bool method_name,
    bool slash_regex, bool wants_regex, bool wants_symbol, CrystalEscapeNext next, CrystalEscapeNext peek, void* context) {
    CrystalOperatorToken result = {0};
    int kind;
    switch (dispatch) {
        case CRYSTAL_LEX_FIXED:
            kind = crystal_fixed_operator(current, next, peek, context);
            if (kind == CRYSTAL_OPERATOR_HEREDOC) result.action = CRYSTAL_OPERATOR_OPEN_HEREDOC;
            else if (kind == CRYSTAL_OPERATOR_LEADING_DOT) {
                result.action = CRYSTAL_OPERATOR_ERROR;
                result.error = ".1 style number literal is not supported, put 0 before dot";
                result.at_start = true;
            }
            break;
        case CRYSTAL_LEX_SIGN:
            result.negative = current == '-';
            kind = crystal_sign_operator(current, next, context);
            if (kind == CRYSTAL_OPERATOR_SIGNED_NUMBER) result.action = CRYSTAL_OPERATOR_SCAN_SIGNED;
            else if (kind == CRYSTAL_OPERATOR_POSTFIX_SIGN) {
                result.action = CRYSTAL_OPERATOR_ERROR;
                result.error = result.negative ? "postfix decrement is not supported, use `exp -= 1`"
                                               : "postfix increment is not supported, use `exp += 1`";
            }
            break;
        case CRYSTAL_LEX_SLASH:
            kind = crystal_slash_operator(method_name, slash_regex, wants_regex, next, context);
            if (kind == CRYSTAL_OPERATOR_REGEX) result.action = CRYSTAL_OPERATOR_OPEN_REGEX;
            break;
        case CRYSTAL_LEX_COLON:
            kind = crystal_colon_operator(wants_symbol, next, context);
            if (kind == CRYSTAL_OPERATOR_SYMBOL) result.action = CRYSTAL_OPERATOR_OPEN_SYMBOL;
            break;
        default:
            return result;
    }
    if (result.action == CRYSTAL_OPERATOR_DIRECT) result.kind = (CrystalTokenKind)kind;
    return result;
}

bool crystal_parse_delimiter_parts(const CrystalDelimiterParseOps* ops, void* context) {
    for (;;) {
        switch (ops->token(context)) {
            case CRYSTAL_TOK_STRING: ops->text(context); break;
            case CRYSTAL_TOK_DELIMITER_END: ops->finish(context); return true;
            case CRYSTAL_TOK_EOF_: return false;
            default: ops->interpolation(context); break;
        }
    }
}

const char* crystal_unterminated_delimiter(CrystalDelimiterKind kind) {
    switch (kind) {
        case CRYSTAL_DELIMITER_COMMAND: return "Unterminated command";
        case CRYSTAL_DELIMITER_REGEX: return "Unterminated regular expression";
        case CRYSTAL_DELIMITER_HEREDOC: return "Unterminated heredoc";
        default: return "Unterminated string literal";
    }
}

CrystalHeredocIndent crystal_trim_heredoc_indent(StrView line, size_t indent, bool interpolation, StrView* trimmed) {
    const size_t prefix = indent < line.len ? indent : line.len;
    for (size_t i = 0; i < prefix; ++i) {
        if (!macro_space((unsigned char)line.ptr[i])) return CRYSTAL_HEREDOC_INDENT_INVALID;
    }
    if (interpolation && line.len < indent) return CRYSTAL_HEREDOC_INDENT_INVALID;
    if (!interpolation && line.len <= indent) {
        *trimmed = sv_make("\n", 1);
        return CRYSTAL_HEREDOC_INDENT_SHORT;
    }
    *trimmed = sv_make(indent ? line.ptr + indent : line.ptr, line.len - indent);
    return CRYSTAL_HEREDOC_INDENT_OK;
}

static void add_heredoc_text(CrystalHeredocPieces* pieces, StrView value) {
    if (pieces->len && array_last(pieces).is_string) {
        str_append(&array_last(pieces).text, value);
    } else {
        const CrystalHeredocPiece piece = {.text = str_from(value), .is_string = true};
        array_push(pieces, piece);
    }
}

static bool flush_heredoc_line(Str* line, size_t indent, bool trim, bool interpolation,
                               CrystalHeredocPieces* pieces) {
    StrView view = str_view(line);
    if (trim && crystal_trim_heredoc_indent(view, indent, interpolation, &view) == CRYSTAL_HEREDOC_INDENT_INVALID)
        return false;
    if (!interpolation || view.len) add_heredoc_text(pieces, view);
    str_clear(line);
    return true;
}

bool crystal_assemble_heredoc(size_t count, size_t indent, CrystalHeredocRead read, void* context,
                              CrystalHeredocPieces* pieces, int* error_line) {
    Str line = STR_INIT;
    bool trim = true;
    int previous_line = 0;
    for (size_t i = 0; i < count; ++i) {
        const CrystalHeredocInput input = read(context, i);
        if (input.is_string) {
            const bool lf = input.text.len && input.text.ptr[0] == '\n';
            const bool crlf = input.text.len >= 2 && input.text.ptr[0] == '\r' && input.text.ptr[1] == '\n';
            const size_t newline = lf ? 1 : crlf ? 2 : 0;
            if (!newline) {
                str_append(&line, input.text);
            } else {
                str_append_n(&line, input.text.ptr, newline);
                if (input.text.len > newline || previous_line != input.line ||
                    i + 1 == count || read(context, i + 1).line != input.line) {
                    *error_line = input.line - 1;
                    if (!flush_heredoc_line(&line, indent, trim, false, pieces)) goto invalid;
                    trim = true;
                }
                str_append_n(&line, input.text.ptr + newline, input.text.len - newline);
            }
        } else {
            *error_line = input.line;
            if (!flush_heredoc_line(&line, indent, trim, true, pieces)) goto invalid;
            const CrystalHeredocPiece piece = {.node = input.node};
            array_push(pieces, piece);
            trim = false;
        }
        previous_line = input.line;
    }
    if (line.len) {
        *error_line = previous_line;
        if (!flush_heredoc_line(&line, indent, trim, false, pieces)) goto invalid;
    }
    str_free(&line);
    return true;
invalid:
    str_free(&line);
    return false;
}

void crystal_free_heredoc_pieces(CrystalHeredocPieces* pieces) {
    for (size_t i = 0; i < pieces->len; ++i) str_free(&pieces->items[i].text);
    array_free(pieces);
}

void crystal_collect_literal_text(Str* out, size_t count, CrystalHeredocRead read, void* context) {
    for (size_t i = 0; i < count; ++i) str_append(out, read(context, i).text);
}

void crystal_collect_heredoc_text(Str* out, const CrystalHeredocPieces* pieces) {
    for (size_t i = 0; i < pieces->len; ++i) str_append(out, str_view(&pieces->items[i].text));
}
