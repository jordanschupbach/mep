#ifndef MEP_FORTRAN_PARSE_TOKEN_ACCESS_H
#define MEP_FORTRAN_PARSE_TOKEN_ACCESS_H

#include "fortran_parse_expr.h"

static inline FortranExprToken fortran_missing_token(void) {
    return (FortranExprToken){.kind = FORTRAN_TOKEN_OP, .text = SV_LIT("")};
}

static inline FortranExprToken fortran_token_at(FortranExprTokens tokens, size_t index) {
    return index < tokens.count ? tokens.get(tokens.context, index) :
           fortran_missing_token();
}

static inline bool fortran_token_is_op(FortranExprTokens tokens, size_t index, const char *op) {
    FortranExprToken token = fortran_token_at(tokens, index);
    return token.kind == FORTRAN_TOKEN_OP && sv_eq_cstr(token.text, op);
}

static inline bool fortran_token_is_keyword(FortranExprTokens tokens, size_t index, const char *keyword) {
    FortranExprToken token = fortran_token_at(tokens, index);
    return token.kind == FORTRAN_TOKEN_NAME && sv_eq_cstr(token.lower, keyword);
}

static inline bool fortran_token_is_name(FortranExprTokens tokens, size_t index) {
    return fortran_token_at(tokens, index).kind == FORTRAN_TOKEN_NAME;
}

#endif
