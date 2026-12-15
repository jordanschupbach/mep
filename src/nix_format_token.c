#include "nix_format_token.h"

#include <string.h>

typedef struct TokenSpelling {
    const char *text;
    const char *forbidden_after;  // NULL for a non-operator
} TokenSpelling;

static const TokenSpelling spellings[NIX_FMT_TOK_COUNT] = {
    [NIX_FMT_TOK_K_ASSERT] = {"assert", NULL},
    [NIX_FMT_TOK_K_ELSE] = {"else", NULL},
    [NIX_FMT_TOK_K_IF] = {"if", NULL},
    [NIX_FMT_TOK_K_IN] = {"in", NULL},
    [NIX_FMT_TOK_K_INHERIT] = {"inherit", NULL},
    [NIX_FMT_TOK_K_LET] = {"let", NULL},
    [NIX_FMT_TOK_K_OR] = {"or", NULL},
    [NIX_FMT_TOK_K_REC] = {"rec", NULL},
    [NIX_FMT_TOK_K_THEN] = {"then", NULL},
    [NIX_FMT_TOK_K_WITH] = {"with", NULL},
    [NIX_FMT_TOK_BRACE_OPEN] = {"{", NULL},
    [NIX_FMT_TOK_BRACE_CLOSE] = {"}", NULL},
    [NIX_FMT_TOK_BRACK_OPEN] = {"[", NULL},
    [NIX_FMT_TOK_BRACK_CLOSE] = {"]", NULL},
    [NIX_FMT_TOK_INTER_OPEN] = {"${", NULL},
    [NIX_FMT_TOK_INTER_CLOSE] = {"}", NULL},
    [NIX_FMT_TOK_PAREN_OPEN] = {"(", NULL},
    [NIX_FMT_TOK_PAREN_CLOSE] = {")", NULL},
    [NIX_FMT_TOK_ASSIGN] = {"=", NULL},
    [NIX_FMT_TOK_AT] = {"@", NULL},
    [NIX_FMT_TOK_COLON] = {":", NULL},
    [NIX_FMT_TOK_COMMA] = {",", NULL},
    [NIX_FMT_TOK_DOT] = {".", NULL},
    [NIX_FMT_TOK_DOUBLE_QUOTE] = {"\"", NULL},
    [NIX_FMT_TOK_DOUBLE_SINGLE_QUOTE] = {"''", NULL},
    [NIX_FMT_TOK_ELLIPSIS] = {"...", NULL},
    [NIX_FMT_TOK_QUESTION] = {"?", ""},
    [NIX_FMT_TOK_SEMICOLON] = {";", NULL},
    [NIX_FMT_TOK_CONCAT] = {"++", ""},
    [NIX_FMT_TOK_MINUS] = {"-", ">"},
    [NIX_FMT_TOK_NEGATE] = {"-", NULL},
    [NIX_FMT_TOK_UPDATE] = {"//", ""},
    [NIX_FMT_TOK_PLUS] = {"+", "+"},
    [NIX_FMT_TOK_MUL] = {"*", "/"},
    [NIX_FMT_TOK_DIV] = {"/", "/*"},
    [NIX_FMT_TOK_AND] = {"&&", ""},
    [NIX_FMT_TOK_OR] = {"||", ""},
    [NIX_FMT_TOK_EQUAL] = {"==", ""},
    [NIX_FMT_TOK_GREATER] = {">", "="},
    [NIX_FMT_TOK_GREATER_EQUAL] = {">=", ""},
    [NIX_FMT_TOK_IMPLIES] = {"->", ""},
    [NIX_FMT_TOK_LESS] = {"<", "=|"},
    [NIX_FMT_TOK_LESS_EQUAL] = {"<=", ""},
    [NIX_FMT_TOK_NOT] = {"!", "="},
    [NIX_FMT_TOK_UNEQUAL] = {"!=", ""},
    [NIX_FMT_TOK_PIPE_FORWARD] = {"|>", ""},
    [NIX_FMT_TOK_PIPE_BACKWARD] = {"<|", ""},
};

const char *nixfmt_token_spelling(NixFmtTokenKind token) {
    return (unsigned)token < NIX_FMT_TOK_COUNT && spellings[token].text ? spellings[token].text : "";
}

bool nixfmt_match_operator(StrView source, size_t *offset, NixFmtTokenKind token) {
    if (*offset >= source.len || (unsigned)token >= NIX_FMT_TOK_COUNT || !spellings[token].forbidden_after) return false;
    const TokenSpelling spelling = spellings[token];
    const StrView text = sv_from_cstr(spelling.text);
    if (!sv_starts_with(sv_tail(source, *offset), text)) return false;
    const size_t end = *offset + text.len;
    if (end < source.len && source.ptr[end] != '\0' && strchr(spelling.forbidden_after, source.ptr[end])) return false;
    *offset = end;
    return true;
}

static char byte_at(StrView source, size_t i) { return i < source.len ? source.ptr[i] : '\0'; }
static bool digit(char c) { return c >= '0' && c <= '9'; }
static bool alpha(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
static bool identifier_byte(char c) { return alpha(c) || digit(c) || c == '_' || c == '\'' || c == '-'; }
static bool path_byte(char c) {
    return alpha(c) || digit(c) || c == '.' || c == '_' || c == '-' || c == '+' || c == '~';
}

static size_t identifier_end(StrView source, size_t start) {
    const char c = byte_at(source, start);
    if (!alpha(c) && c != '_') return start;
    size_t end = start + 1;
    while (identifier_byte(byte_at(source, end))) ++end;
    static const char *const reserved[] = {"let", "in", "if", "then", "else", "assert", "with", "rec", "inherit"};
    const StrView word = sv_sub(source, start, end - start);
    for (size_t i = 0; i < sizeof(reserved) / sizeof(reserved[0]); ++i) {
        if (sv_eq_cstr(word, reserved[i])) return start;
    }
    return end;
}

static size_t digits_end(StrView source, size_t start) {
    while (digit(byte_at(source, start))) ++start;
    return start;
}

// (([1-9][0-9]*\.[0-9]*)|(0?\.[0-9]+))([Ee][+-]?[0-9]+)?
static size_t float_end(StrView source, size_t start) {
    const char first = byte_at(source, start);
    size_t pos = start;
    if (first >= '1' && first <= '9') {
        pos = digits_end(source, start + 1);
        if (byte_at(source, pos) != '.') return start;
        pos = digits_end(source, pos + 1);
    } else {
        if (first == '0') ++pos;
        if (byte_at(source, pos) != '.' || !digit(byte_at(source, pos + 1))) return start;
        pos = digits_end(source, pos + 2);
    }
    const char exponent = byte_at(source, pos);
    if (exponent == 'e' || exponent == 'E') {
        ++pos;
        const char sign = byte_at(source, pos);
        if (sign == '+' || sign == '-') ++pos;
        if (!digit(byte_at(source, pos))) return start;
        pos = digits_end(source, pos + 1);
    }
    return pos;
}

static size_t environment_path_end(StrView source, size_t start) {
    if (byte_at(source, start) != '<' || !path_byte(byte_at(source, start + 1))) return start;
    size_t pos = start + 2;
    while (path_byte(byte_at(source, pos))) ++pos;
    while (byte_at(source, pos) == '/' && path_byte(byte_at(source, pos + 1))) {
        pos += 2;
        while (path_byte(byte_at(source, pos))) ++pos;
    }
    return byte_at(source, pos) == '>' ? pos + 1 : start;
}

bool nixfmt_scan_value(StrView source, size_t *offset, NixFmtTokenKind token, StrView *value) {
    const size_t start = *offset;
    size_t end;
    switch (token) {
        case NIX_FMT_TOK_IDENTIFIER: end = identifier_end(source, start); break;
        case NIX_FMT_TOK_INTEGER: end = digits_end(source, start); break;
        case NIX_FMT_TOK_FLOAT: end = float_end(source, start); break;
        case NIX_FMT_TOK_ENV_PATH: end = environment_path_end(source, start); break;
        default: return false;
    }
    if (end == start) return false;
    const size_t brackets = token == NIX_FMT_TOK_ENV_PATH ? 1 : 0;
    *value = sv_sub(source, start + brackets, end - start - 2 * brackets);
    *offset = end;
    return true;
}
