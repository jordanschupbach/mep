#ifndef MEP_FORTRAN_PARSE_FIXED_H
#define MEP_FORTRAN_PARSE_FIXED_H

#include "fortran_parse_expr.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct FortranFixedName {
    Str text, lower;
    size_t end_index;
    FortranSourcePos end;
} FortranFixedName;

/* A successful merge candidate owns text and lower. */
bool fortran_fixed_merge_name(FortranExprTokens tokens, size_t index, FortranFixedName *merged);
/* The split tokens borrow the original token's spelling. */
size_t fortran_fixed_split_keyword(FortranExprToken token, FortranExprToken split[3]);
bool fortran_construct_prefix(FortranExprTokens tokens, size_t index);

#ifdef __cplusplus
}
#endif
#endif
