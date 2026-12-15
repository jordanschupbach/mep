#ifndef MEP_JULIA_PACKAGE_INDEX_H
#define MEP_JULIA_PACKAGE_INDEX_H

#include "base/str.h"
#include "julia_lsp_vocab.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct JuliaPackage JuliaPackage;

typedef struct JuliaPackageRow {
    JuliaLspApi api;
    bool exported, extends_base, has_location;
    int line, col;
} JuliaPackageRow;

JuliaPackage *julia_package_new(StrView name, StrView file);
void julia_package_release(const JuliaPackage *package);
void julia_package_set_doc(JuliaPackage *package, StrView doc);
void julia_package_set_complete(JuliaPackage *package, bool complete);
void julia_package_export(JuliaPackage *package, StrView name);
void julia_package_add_row(JuliaPackage *package, StrView name, StrView kind,
                            StrView signature, StrView doc, bool extends_base,
                            bool has_location, int line, int col);
/** @brief Finalizes name lookup before publishing the immutable package. */
void julia_package_finish(JuliaPackage *package);
const char *julia_package_name(const JuliaPackage *package);
const char *julia_package_file(const JuliaPackage *package);
const char *julia_package_doc(const JuliaPackage *package);
bool julia_package_complete(const JuliaPackage *package);
const JuliaPackageRow *julia_package_rows(const JuliaPackage *package, size_t *count);
const JuliaPackageRow *const *julia_package_named_rows(const JuliaPackage *package, StrView name, size_t *count);

typedef JuliaPackage *(*JuliaPackageBuild)(void *context, StrView name, const char *file);

/** @brief Returns an owned reference or NULL. The build callback runs under the cache lock. */
const JuliaPackage *julia_package_find(StrView name, StrView from, JuliaPackageBuild build, void *context);
void julia_package_set_load_path(const StrView *entries, size_t count, bool override_path);

#ifdef __cplusplus
}
#endif
#endif
