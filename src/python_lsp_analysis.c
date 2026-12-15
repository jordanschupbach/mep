#include "python_lsp_analysis.h"

void python_lsp_analyze(PythonLspAnalysis *analysis, PythonLspSource source, const PyNode *module) {
    *analysis = (PythonLspAnalysis){0};
    python_collect_bindings(source, module, &analysis->scopes, &analysis->bindings,
                            &analysis->attributes, &analysis->star_import, &analysis->dynamic_namespace);
    analysis->classes = python_lsp_classes(source, &analysis->scopes, &analysis->bindings, module);
}

void python_lsp_analysis_free(PythonLspAnalysis *analysis) {
    python_lsp_classes_free(&analysis->classes);
    python_attribute_uses_free(&analysis->attributes);
    python_binding_table_free(&analysis->bindings);
    python_scopes_free(&analysis->scopes);
}
