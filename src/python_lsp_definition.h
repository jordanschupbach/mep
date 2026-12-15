#ifndef MEP_PYTHON_LSP_DEFINITION_H
#define MEP_PYTHON_LSP_DEFINITION_H

#include "python_lsp_analysis.h"
#include "python_ast_native.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    bool found;
    Str path;
    PythonPosition pos;
} PythonDefinition;

PythonDefinition python_lsp_definition(const PythonLspAnalysis *analysis, const PythonParseResult *parse,
                                       PythonPosition pos, StrView doc_dir, bool check_files);

typedef void (*PythonOfferModule)(void *context, StrView name, bool package);
void python_lsp_sibling_modules(StrView directory, StrView file_name,
                                PythonOfferModule offer, void *context);

#ifdef __cplusplus
}
#endif
#endif
