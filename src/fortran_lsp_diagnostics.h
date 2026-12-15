#ifndef MEP_FORTRAN_LSP_DIAGNOSTICS_H
#define MEP_FORTRAN_LSP_DIAGNOSTICS_H

#include "fortran_lsp_lint.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct FortranDiagnosticRecord {
    FortranLintDiag diag;
    Str code, message;
    size_t ordinal;
} FortranDiagnosticRecord;

typedef ARRAY(FortranDiagnosticRecord) FortranDiagnostics;

void fortran_diagnostics_add(FortranDiagnostics *diagnostics, const FortranLintDiag *diag);
void fortran_diagnostics_sort(FortranDiagnostics *diagnostics);
void fortran_diagnostics_free(FortranDiagnostics *diagnostics);
Str fortran_diagnostic_format(StrView path, const FortranLintDiag *diag);
bool fortran_diagnostic_fails(int severity);
Str fortran_diagnostic_check_source(StrView text, StrView path);

#ifdef __cplusplus
}

#endif
#endif
