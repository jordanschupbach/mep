#ifndef MEP_LISP_LSP_LIBRARY_PATH_H
#define MEP_LISP_LSP_LIBRARY_PATH_H

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct LispLibPath {
    Str text;
    size_t root_width;  // Retained for paths appended to a separator-only root.
} LispLibPath;

StrView lisp_lib_path_parent(StrView path);
Str lisp_lib_normalize_path(StrView path);
LispLibPath lisp_lib_path_from(StrView path);
LispLibPath lisp_lib_path_join(const LispLibPath *base, StrView component);
Str lisp_lib_path_source_file(const LispLibPath *base, StrView component);

#ifdef __cplusplus
}
#endif
#endif
