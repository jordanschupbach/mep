#ifndef MEP_PASCAL_LEXER_H
#define MEP_PASCAL_LEXER_H

#include "base/array.h"
#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum PascalTokenKind {
    PASCAL_IDENTIFIER,
    PASCAL_NUMBER,
    PASCAL_STRING,
    PASCAL_CHAR,
    PASCAL_OPERATOR,
    PASCAL_PUNCT,
    PASCAL_COMMENT,
    PASCAL_DOC_COMMENT,
    PASCAL_DIRECTIVE,
    PASCAL_NEWLINE
} PascalTokenKind;

typedef struct PascalToken {
    PascalTokenKind kind;
    StrView text;
    size_t offset;
    int line, col, end_line;  // Zero-based source coordinates.
} PascalToken;

typedef ARRAY(PascalToken) PascalTokens;

typedef struct PascalLexResult {
    PascalTokens tokens;
    Str error;
    int error_line;
} PascalLexResult;

/** Builds tokens that borrow source and retains tokens even on lexical error. */
void pascal_lex(StrView source, PascalLexResult *result);
void pascal_lex_free(PascalLexResult *result);
void pascal_lower(StrView source, Str *out);
bool pascal_is_reserved(StrView word);

#ifdef __cplusplus
}
#endif
#endif
