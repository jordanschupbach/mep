#ifndef MEP_PYTHON_LSP_IMPORT_H
#define MEP_PYTHON_LSP_IMPORT_H

#include "python_nodes.h"

#ifdef __cplusplus
extern "C" {
#endif

Str python_lsp_import_target(const PyNode *module, const StrView *lines, size_t count, PyPos pos);

#ifdef __cplusplus
}
#endif
#endif
