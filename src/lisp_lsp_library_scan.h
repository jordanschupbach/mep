#ifndef MEP_LISP_LSP_LIBRARY_SCAN_H
#define MEP_LISP_LSP_LIBRARY_SCAN_H

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief Scans for ASDF files in native directory order, bounded by the shared entry budget. */
StrList lisp_lib_scan_asds(StrView root, int max_depth, size_t *budget, bool skip_dirs);
/** @brief Lists immediate build directories, excluding links. */
StrList lisp_lib_scan_build_dirs(StrView root);
/** @brief Splits a platform path-list variable, with leading tilde expansion from HOME. */
StrList lisp_lib_env_paths(const char *var);

#ifdef __cplusplus
}
#endif
#endif
