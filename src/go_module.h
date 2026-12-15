#ifndef MEP_GO_MODULE_H
#define MEP_GO_MODULE_H

#include "base/array.h"
#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct GoModuleRequirement {
    StrView path;
    StrView version;
} GoModuleRequirement;

typedef struct GoModuleReplacement {
    StrView old_path;
    StrView old_version;
    StrView new_path;
    StrView new_version;
} GoModuleReplacement;

typedef struct GoModule {
    bool ok;
    StrView path;
    ARRAY(GoModuleRequirement) requirements;
    ARRAY(GoModuleReplacement) replacements;
} GoModule;

/** @brief Parses go.mod metadata. The result's text fields borrow source. */
GoModule go_module_parse(StrView source);
void go_module_free(GoModule *module);
/** @brief Returns the first value for -flag= or --flag= in GOFLAGS text. */
StrView go_module_flag(StrView flags, StrView name);
/** @brief Replaces out with the module cache's escaped form of path. */
void go_module_escape_path(StrView path, Str *out);
/** @brief Tests an import path prefix at a slash boundary and returns its suffix. */
bool go_module_import_suffix(StrView path, StrView prefix, StrView *suffix);

#ifdef __cplusplus
}
#endif

#endif
