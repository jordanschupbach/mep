#ifndef MEP_LISP_LSP_LIBRARY_DISCOVER_H
#define MEP_LISP_LSP_LIBRARY_DISCOVER_H

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief Candidate directory scans. Results belong to the caller of the callback. */
typedef StrList (*LispLibCachedWalk)(StrView root, int depth, bool skip_dirs, int ttl_seconds);
/** @brief Normalizes explicit paths with the caller's path representation. */
typedef Str (*LispLibNormalizePath)(StrView path);

Str lisp_lib_project_root(StrView doc_path);
StrList lisp_lib_discover_asds(StrView doc_path, LispLibCachedWalk walk, LispLibNormalizePath normalize);
StrList lisp_lib_discover_registry(const StrView *names, size_t count, LispLibCachedWalk walk);
StrList lisp_lib_discover_build_asds(StrView doc_path, LispLibCachedWalk walk);

#ifdef __cplusplus
}
#endif
#endif
