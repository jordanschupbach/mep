#ifndef MEP_GO_PKG_INDEX_H
#define MEP_GO_PKG_INDEX_H

#include "base/array.h"
#include "go_lsp_pkgdoc_wire.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct GoPkgEntry {
    Str kind, name, signature, doc, file;
    int line;
} GoPkgEntry;

typedef struct GoPkgImport {
    Str name, path;
} GoPkgImport;

typedef ARRAY(GoPkgEntry) GoPkgEntries;
typedef ARRAY(GoPkgImport) GoPkgImports;

typedef struct GoPkgIndex {
    bool ok;
    Str dir, name, doc;
    GoPkgEntries entries;
    GoPkgImports imports;
} GoPkgIndex;

/** @brief Initializes an owned index from borrowed Go files, in their supplied order. */
void go_pkg_index_sources(GoPkgIndex *out, const GoLspDocSource *files, size_t count, bool all);
/** @brief Initializes an owned index for the directory's non-test Go files. */
void go_pkg_index_directory(GoPkgIndex *out, StrView dir, bool all);
void go_pkg_index_free(GoPkgIndex *index);
bool go_pkg_is_source(StrView filename);
Str go_pkg_signature_summary(StrView kind, StrView name, StrView signature);
void go_pkg_export_row(Str *out, StrView kind, StrView name, StrView signature, StrView file, int line);
void go_pkg_exports_table(const GoPkgIndex *index, Str *out);

#ifdef __cplusplus
}
#endif
#endif
