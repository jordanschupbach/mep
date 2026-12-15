#ifndef MEP_COBOL_LSP_LEX_H
#define MEP_COBOL_LSP_LEX_H

#include "cobol_syntax.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum CobolLspTokenKind {
    COBOL_LSP_WORD, COBOL_LSP_NUMBER, COBOL_LSP_STRING, COBOL_LSP_PERIOD, COBOL_LSP_OTHER,
} CobolLspTokenKind;

typedef struct CobolLspToken {
    CobolLspTokenKind kind;
    StrView text;
    Str value;  // owned uppercase word, numeric spelling, or unquoted literal
    int col, end_col;
} CobolLspToken;

/** @brief Reads the next token in the given code range and advances the byte column. */
bool cobol_lsp_lex_next(StrView line, int end, int *column, CobolLspToken *token);
bool cobol_lsp_valid_level(StrView digits);
/** @brief Returns owned text with whitespace outside literals collapsed. */
Str cobol_lsp_squeeze(StrView source);

#ifdef __cplusplus
}
#endif
#endif
