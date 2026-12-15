#ifndef MEP_PROLOG_LSP_DIAGNOSTICS_H
#define MEP_PROLOG_LSP_DIAGNOSTICS_H

#include "prolog_lsp_source.h"
#include "prolog_lsp_decl.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    int line, col, end_line, end_col;
    const char *code;
    Str message;
    bool warning;
} PrologDiagnostic;
typedef ARRAY(PrologDiagnostic) PrologDiagnostics;

PrologDiagnostics prolog_lsp_tree_diagnostics(const PrologSource *source, const PrologDeclarations *file);
Str prolog_lsp_format_diagnostic(StrView path, int line, int col, int severity, StrView code, StrView message);
bool prolog_lsp_diagnostic_fails(int severity);
void prolog_lsp_tree_diagnostics_free(PrologDiagnostics *diagnostics);

#ifdef __cplusplus
}
#endif
#endif
