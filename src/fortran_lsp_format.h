#ifndef MEP_FORTRAN_LSP_FORMAT_H
#define MEP_FORTRAN_LSP_FORMAT_H

#include "fortran_parse_assembly.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct FortranFormatEdit {
    FortranSourcePos start, end;
    Str text;
} FortranFormatEdit;

/* Returns true when the caller receives a replacement edit. */
bool fortran_lsp_format_edit(const StrList *lines, StrView path, FortranFormatEdit *edit, Str *error);

#ifdef __cplusplus
}
#endif
#endif
