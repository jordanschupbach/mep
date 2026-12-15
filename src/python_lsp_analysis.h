#ifndef MEP_PYTHON_LSP_ANALYSIS_H
#define MEP_PYTHON_LSP_ANALYSIS_H

#include "python_lsp_classes.h"
#include "python_lsp_collect.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    PythonScopes scopes;
    PythonBindingTable bindings;
    PythonClasses classes;
    PythonAttributeUses attributes;
    bool star_import, dynamic_namespace;
} PythonLspAnalysis;

// The source and syntax tree must outlive the analysis.
void python_lsp_analyze(PythonLspAnalysis *analysis, PythonLspSource source, const PyNode *module);
void python_lsp_analysis_free(PythonLspAnalysis *analysis);

#ifdef __cplusplus
}
#endif
#endif
