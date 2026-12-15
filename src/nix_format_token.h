#ifndef MEP_NIX_FORMAT_TOKEN_H
#define MEP_NIX_FORMAT_TOKEN_H

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum NixFmtTokenKind {
    NIX_FMT_TOK_INTEGER,
    NIX_FMT_TOK_FLOAT,
    NIX_FMT_TOK_IDENTIFIER,
    NIX_FMT_TOK_ENV_PATH,
    NIX_FMT_TOK_K_ASSERT,
    NIX_FMT_TOK_K_ELSE,
    NIX_FMT_TOK_K_IF,
    NIX_FMT_TOK_K_IN,
    NIX_FMT_TOK_K_INHERIT,
    NIX_FMT_TOK_K_LET,
    NIX_FMT_TOK_K_OR,
    NIX_FMT_TOK_K_REC,
    NIX_FMT_TOK_K_THEN,
    NIX_FMT_TOK_K_WITH,
    NIX_FMT_TOK_BRACE_OPEN,
    NIX_FMT_TOK_BRACE_CLOSE,
    NIX_FMT_TOK_BRACK_OPEN,
    NIX_FMT_TOK_BRACK_CLOSE,
    NIX_FMT_TOK_INTER_OPEN,
    NIX_FMT_TOK_INTER_CLOSE,
    NIX_FMT_TOK_PAREN_OPEN,
    NIX_FMT_TOK_PAREN_CLOSE,
    NIX_FMT_TOK_ASSIGN,
    NIX_FMT_TOK_AT,
    NIX_FMT_TOK_COLON,
    NIX_FMT_TOK_COMMA,
    NIX_FMT_TOK_DOT,
    NIX_FMT_TOK_DOUBLE_QUOTE,
    NIX_FMT_TOK_DOUBLE_SINGLE_QUOTE,
    NIX_FMT_TOK_ELLIPSIS,
    NIX_FMT_TOK_QUESTION,
    NIX_FMT_TOK_SEMICOLON,
    NIX_FMT_TOK_CONCAT,
    NIX_FMT_TOK_NEGATE,
    NIX_FMT_TOK_UPDATE,
    NIX_FMT_TOK_PLUS,
    NIX_FMT_TOK_MINUS,
    NIX_FMT_TOK_MUL,
    NIX_FMT_TOK_DIV,
    NIX_FMT_TOK_AND,
    NIX_FMT_TOK_OR,
    NIX_FMT_TOK_EQUAL,
    NIX_FMT_TOK_GREATER,
    NIX_FMT_TOK_GREATER_EQUAL,
    NIX_FMT_TOK_IMPLIES,
    NIX_FMT_TOK_LESS,
    NIX_FMT_TOK_LESS_EQUAL,
    NIX_FMT_TOK_NOT,
    NIX_FMT_TOK_UNEQUAL,
    NIX_FMT_TOK_PIPE_FORWARD,
    NIX_FMT_TOK_PIPE_BACKWARD,
    NIX_FMT_TOK_COUNT,
} NixFmtTokenKind;

const char *nixfmt_token_spelling(NixFmtTokenKind token);

// On success, advances offset and returns a value view borrowing from source.
// On failure, leaves the offset unchanged.
bool nixfmt_scan_value(StrView source, size_t *offset, NixFmtTokenKind token, StrView *value);
bool nixfmt_match_operator(StrView source, size_t *offset, NixFmtTokenKind token);

#ifdef __cplusplus
}
#endif
#endif
