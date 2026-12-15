#ifndef MEP_HASKELL_LSP_LEX_H
#define MEP_HASKELL_LSP_LEX_H

#include "base/array.h"
#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum HaskellTokenKind {
    HS_TOK_VAR_ID, HS_TOK_CON_ID, HS_TOK_VAR_SYM, HS_TOK_CON_SYM, HS_TOK_KEYWORD, HS_TOK_RESERVED_OP,
    HS_TOK_SPECIAL, HS_TOK_NUMBER, HS_TOK_STRING, HS_TOK_CHAR, HS_TOK_COMMENT, HS_TOK_PRAGMA, HS_TOK_CPP,
} HaskellTokenKind;

typedef struct HaskellToken {
    HaskellTokenKind kind;
    StrView text, qual, name;
    int line, col, end_line, end_col;
    size_t off;
    bool first;
} HaskellToken;

typedef ARRAY(HaskellToken) HaskellTokens;

bool haskell_id_start(unsigned char ch);
bool haskell_id_char(unsigned char ch);
bool haskell_symbol_char(unsigned char ch);
bool haskell_keyword(StrView name);
/** @brief Lexes borrowed source. Token text views are valid while source is alive. */
HaskellTokens haskell_lex(StrView source);
void haskell_tokens_free(HaskellTokens *tokens);

#ifdef __cplusplus
}
#endif
#endif
