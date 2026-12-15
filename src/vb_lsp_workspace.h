#ifndef MEP_VB_LSP_WORKSPACE_H
#define MEP_VB_LSP_WORKSPACE_H

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Returns normalized paths in discovery order. Explicit file roots are accepted as given. */
StrList vb_lsp_workspace_files(const StrView *roots, size_t count, const char *search_path);

#ifdef __cplusplus
}
#endif

#endif
