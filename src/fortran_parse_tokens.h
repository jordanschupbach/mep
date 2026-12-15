#ifndef MEP_FORTRAN_PARSE_TOKENS_H
#define MEP_FORTRAN_PARSE_TOKENS_H

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum FortranTokenKind {
    FORTRAN_TOKEN_NAME, FORTRAN_TOKEN_INT, FORTRAN_TOKEN_REAL, FORTRAN_TOKEN_STRING,
    FORTRAN_TOKEN_BOZ, FORTRAN_TOKEN_HOLLERITH, FORTRAN_TOKEN_DOT_OP, FORTRAN_TOKEN_LOGICAL,
    FORTRAN_TOKEN_OP
} FortranTokenKind;

typedef void (*FortranEmitToken)(void *context, FortranTokenKind kind, size_t first, size_t end);

void fortran_scan_tokens(StrView text, FortranEmitToken emit, void *context);
bool fortran_path_fixed_form(StrView path);
bool fortran_path_preprocessed(StrView path);
StrList fortran_source_lines(StrView source);
Str fortran_decode_source(StrView bytes);

#ifdef __cplusplus
}
#endif

#endif
