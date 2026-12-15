#ifndef MEP_PROLOG_LSP_WORKSPACE_H
#define MEP_PROLOG_LSP_WORKSPACE_H

#include "base/array.h"
#include "lsp_workspace_files.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    Str path, real;
} PrologWorkspacePath;
typedef ARRAY(PrologWorkspacePath) PrologWorkspacePaths;

StrList prolog_lsp_import_candidates(StrView document_path, StrView import_path);
bool prolog_lsp_library_matches(StrView path, StrView module, StrView library);
PrologWorkspacePaths prolog_lsp_workspace_paths(const StrView *roots, size_t count);
void prolog_lsp_workspace_paths_free(PrologWorkspacePaths *paths);

#ifdef __cplusplus
}
#endif
#endif
