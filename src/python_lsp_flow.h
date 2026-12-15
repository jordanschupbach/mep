#ifndef MEP_PYTHON_LSP_FLOW_H
#define MEP_PYTHON_LSP_FLOW_H

#include "python_nodes.h"

#ifdef __cplusplus
extern "C" {
#endif

bool python_lsp_is_terminator(const PyNode *node);
bool python_lsp_identity_unsafe(const PyNode *node);
bool python_lsp_mutable_default(const PyNode *node);

#ifdef __cplusplus
}
#endif
#endif
