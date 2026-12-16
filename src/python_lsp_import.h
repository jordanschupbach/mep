#ifndef MEP_PYTHON_LSP_IMPORT_H
#define MEP_PYTHON_LSP_IMPORT_H

#include "python_nodes.h"

Str python_lsp_import_target(const PyNode *module, const StrView *lines, size_t count, PyPos pos);

#endif
