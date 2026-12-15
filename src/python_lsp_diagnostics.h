#ifndef MEP_PYTHON_LSP_DIAGNOSTICS_H
#define MEP_PYTHON_LSP_DIAGNOSTICS_H

#include "python_lsp_source.h"
#include "python_ast_native.h"
#include "python_lsp_analysis.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    PY_DIAG_ERROR = 1, PY_DIAG_WARNING = 2, PY_DIAG_INFORMATION = 3, PY_DIAG_HINT = 4,
} PythonTreeSeverity;

typedef struct {
    int line, col_start, col_end;
    PythonTreeSeverity severity;
    const char *code;
    Str message;
} PythonTreeDiagnostic;

typedef ARRAY(PythonTreeDiagnostic) PythonTreeDiagnostics;

PythonTreeDiagnostics python_lsp_diagnostics(PythonLspSource source, const PythonParseResult *parse,
                                             const PythonLspAnalysis *analysis, StrView file_name, int max_line_length);
PythonTreeDiagnostics python_lsp_tree_diagnostics(PythonLspSource source, const PyNode *module);
void python_lsp_tree_diagnostics_free(PythonTreeDiagnostics *diagnostics);

#ifdef __cplusplus
}
#endif
#endif
