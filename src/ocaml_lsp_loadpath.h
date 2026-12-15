#ifndef MEP_OCAML_LSP_LOADPATH_H
#define MEP_OCAML_LSP_LOADPATH_H

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct OcamlSearchEnv {
    StrView dir;
    const StrView *includes;
    size_t include_count;
} OcamlSearchEnv;

typedef struct OcamlModuleFiles {
    Str mli, ml;
} OcamlModuleFiles;

typedef struct OcamlFileStamp {
    int64_t mtime, size;
} OcamlFileStamp;

bool ocaml_loadpath_file_stamp(const char *path, OcamlFileStamp *stamp);
StrView ocaml_loadpath_parent(StrView path);
Str ocaml_loadpath_module_name(StrView path);
bool ocaml_loadpath_is_interface(StrView path);

void ocaml_loadpath_set_workspace(StrView root);
void ocaml_loadpath_reset(void);
Str ocaml_loadpath_stdlib(void);
StrList ocaml_loadpath_libraries(const OcamlSearchEnv *env);
OcamlModuleFiles ocaml_loadpath_find(StrView name, const OcamlSearchEnv *env);
// Names from the workspace and libraries. The caller adds the Stdlib exports.
StrList ocaml_loadpath_modules(const OcamlSearchEnv *env);

#ifdef __cplusplus
}
#endif
#endif
