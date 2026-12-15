#ifndef MEP_VB_LSP_PROJECT_H
#define MEP_VB_LSP_PROJECT_H

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Returns an owned project path, or an empty string and an error message. */
Str vb_lsp_run_project(StrView file, StrView cache_dir, Str *error);

#ifdef __cplusplus
}
#endif
#endif
