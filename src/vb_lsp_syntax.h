#ifndef MEP_VB_LSP_SYNTAX_H
#define MEP_VB_LSP_SYNTAX_H

#include "vb_lsp_source.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct VbSyntaxDiagnostic {
    int line, col, end_line, end_col;
    const char *code;
    Str message;
} VbSyntaxDiagnostic;

typedef struct VbSyntaxFold {
    int start_line, end_line;
    const char *kind;
} VbSyntaxFold;

typedef ARRAY(VbSyntaxDiagnostic) VbSyntaxDiagnostics;
typedef ARRAY(VbSyntaxFold) VbSyntaxFolds;

VbSyntaxDiagnostics vb_lsp_syntax_diagnostics(const VbLspSource *source);
void vb_lsp_syntax_diagnostics_free(VbSyntaxDiagnostics *diagnostics);
Str vb_lsp_format_diagnostic(StrView path, int line, int col, int severity, StrView message, StrView code);
bool vb_lsp_diagnostic_fails(int severity);
/* Release the result with array_free. */
VbSyntaxFolds vb_lsp_syntax_folds(const VbLspSource *source);

#ifdef __cplusplus
}
#endif

#endif
