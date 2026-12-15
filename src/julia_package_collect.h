#ifndef MEP_JULIA_PACKAGE_COLLECT_H
#define MEP_JULIA_PACKAGE_COLLECT_H

#include "julia_package_index.h"
#include "julia_lsp_wire.h"

#ifdef __cplusplus
extern "C" {
#endif

void julia_lsp_import(JuliaWireDocument *document, int node, int scope, bool is_using);

/** @brief Reads, parses, and indexes a package source file. */
JuliaPackage *julia_package_build_source(void *context, StrView name, const char *file);

#ifdef __cplusplus
}
#endif
#endif
