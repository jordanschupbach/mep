#ifndef MEP_OCAML_LSP_CACHE_H
#define MEP_OCAML_LSP_CACHE_H

#include "ocaml_lsp_index.h"
#include "ocaml_lsp_loadpath.h"

#ifdef __cplusplus
extern "C" {
#endif

// The returned entries are borrowed until replacement or cache reset.
OcamlIndexedModule *ocaml_module_cache_file(StrView path);
OcamlIndexedModule *ocaml_module_cache_builtin(StrView name);
OcamlIndexedModule *ocaml_module_cache_stdlib(void);
OcamlIndexedModule *ocaml_module_cache_load(StrView name, const OcamlSearchEnv *env);
StrList ocaml_module_cache_names(const OcamlSearchEnv *env);
void ocaml_module_cache_reset(void);

#ifdef __cplusplus
}
#endif
#endif
