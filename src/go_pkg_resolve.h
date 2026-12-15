#ifndef MEP_GO_PKG_RESOLVE_H
#define MEP_GO_PKG_RESOLVE_H

#include "go_module.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct GoPkgModule {
    Str root, source;
    GoModule module;
} GoPkgModule;

GoPkgModule go_pkg_find_module(StrView dir);
void go_pkg_module_free(GoPkgModule *module);
/** @brief Resolves an import to a directory. why, if supplied, is replaced on success. */
Str go_pkg_resolve_import(StrView path, StrView dir, Str *why);

#ifdef __cplusplus
}
#endif
#endif
