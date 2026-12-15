#ifndef MEP_FORTRAN_PARSE_REFERENCES_H
#define MEP_FORTRAN_PARSE_REFERENCES_H

#include "fortran_parse_expr.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct FortranParsedRef {
    Str name;
    FortranSourcePos pos, end;
    FortranRefContext context;
    int args, base;
    bool has_args;
} FortranParsedRef;

typedef struct FortranParsedLabel {
    Str text;
    FortranSourcePos pos;
} FortranParsedLabel;

typedef struct FortranParsedReferences {
    ARRAY(FortranParsedRef) refs;
    ARRAY(FortranParsedLabel) labels;
} FortranParsedReferences;

void fortran_refs_add(FortranParsedReferences *records, FortranExprRef ref);
void fortran_refs_add_label(FortranParsedReferences *records, FortranExprToken token);
FortranExprRef fortran_refs_get(const FortranParsedReferences *records, size_t index);
void fortran_refs_truncate(FortranParsedReferences *records, size_t count);
bool fortran_refs_scan(FortranParsedReferences *records, FortranExprTokens tokens, size_t start, size_t end,
                       FortranRefContext first, size_t max_depth, void (*depth_error)(void *, size_t), void *ctx);
void fortran_refs_free(FortranParsedReferences *records);

#ifdef __cplusplus
}
#endif
#endif
