#ifndef MEP_PYTHON_LSP_REFS_H
#define MEP_PYTHON_LSP_REFS_H

#include "python_lsp_analysis.h"
#include "python_ast_native.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    int line, col_start, col_end;
    bool is_write;
} PythonReference;

typedef struct {
    ARRAY(PythonReference) refs;
    Str rename_blocked_reason;
    StrView name;  // Borrows the parsed tree.
} PythonReferences;

PythonReferences python_lsp_references(const PythonLspAnalysis *analysis, const PythonParseResult *parse,
                                       PythonPosition pos);
void python_lsp_references_free(PythonReferences *references);

#ifdef __cplusplus
}
#endif
#endif
