#ifndef MEP_PYTHON_LSP_SOURCE_H
#define MEP_PYTHON_LSP_SOURCE_H

#include "python_nodes.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    const StrView *lines;
    size_t count;
} PythonLspSource;

Str python_lsp_node_text(PythonLspSource source, const PyNode *node);
StrView python_lsp_docstring(const PyNode *node);
Str python_lsp_decorator_text(PythonLspSource source, const PyNode *node);
Str python_lsp_parameter_text(PythonLspSource source, const PyNode *param);
Str python_lsp_function_signature(PythonLspSource source, const PyNode *function);

#ifdef __cplusplus
}
#endif
#endif
