#ifndef MEP_R_LSP_PARSE_RULES_H
#define MEP_R_LSP_PARSE_RULES_H

#include "r_lsp_lex.h"

#ifdef __cplusplus
extern "C" {
#endif

enum {
    R_PREC_HELP = 1,
    R_PREC_EQ,
    R_PREC_ASSIGN,
    R_PREC_RIGHT,
    R_PREC_TILDE,
    R_PREC_OR,
    R_PREC_AND,
    R_PREC_NOT,
    R_PREC_COMPARE,
    R_PREC_ADD,
    R_PREC_MUL,
    R_PREC_SPECIAL,
    R_PREC_COLON,
    R_PREC_UNARY,
    R_PREC_POWER,
    R_PREC_ARG = R_PREC_ASSIGN,
    R_PARSE_MAX_ERRORS = 25,
};

int r_lsp_binary_precedence(RLexKind kind, StrView text, bool *right_associative);
int r_lsp_unary_precedence(RLexKind kind, StrView text);
Str r_lsp_describe_token(RLexKind kind, StrView text);
bool r_lsp_statement_end(RLexKind kind);

#ifdef __cplusplus
}
#endif
#endif
