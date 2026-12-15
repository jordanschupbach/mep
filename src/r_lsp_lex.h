#ifndef MEP_R_LSP_LEX_H
#define MEP_R_LSP_LEX_H

#include "base/array.h"
#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    R_TOKEN_END,
    R_TOKEN_IDENT,
    R_TOKEN_NUM,
    R_TOKEN_STR,
    R_TOKEN_TRUE,
    R_TOKEN_FALSE,
    R_TOKEN_NULL,
    R_TOKEN_NA,
    R_TOKEN_INF,
    R_TOKEN_NAN,
    R_TOKEN_IF,
    R_TOKEN_ELSE,
    R_TOKEN_FOR,
    R_TOKEN_WHILE,
    R_TOKEN_REPEAT,
    R_TOKEN_FUNCTION,
    R_TOKEN_BREAK,
    R_TOKEN_NEXT,
    R_TOKEN_IN,
    R_TOKEN_DOTS,
    R_TOKEN_OP,
    R_TOKEN_LPAREN,
    R_TOKEN_RPAREN,
    R_TOKEN_LBRACE,
    R_TOKEN_RBRACE,
    R_TOKEN_LBRACKET,
    R_TOKEN_DBL_LBRACKET,
    R_TOKEN_RBRACKET,
    R_TOKEN_COMMA,
    R_TOKEN_SEMI,
    R_TOKEN_NEWLINE,
} RLexKind;

typedef struct {
    int line, col, end_line, end_col;
} RLexRange;

typedef struct {
    RLexKind kind;
    Str text;
    RLexRange range;
    bool backticked, unterminated;
} RLexToken;

typedef struct {
    Str text;
    RLexRange range;
    bool roxygen;
} RLexComment;

typedef ARRAY(RLexToken) RLexTokens;
typedef ARRAY(RLexComment) RLexComments;

typedef struct {
    RLexTokens tokens;
    RLexComments comments;
} RLexResult;

RLexResult r_lsp_tokenize(const StrView *lines, size_t count, bool collect_comments);
void r_lsp_lex_free(RLexResult *result);
bool r_lsp_range_contains(RLexRange range, int line, int col);

#ifdef __cplusplus
}
#endif
#endif
