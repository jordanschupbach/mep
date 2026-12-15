#ifndef MEP_PASCAL_LSP_WORKSPACE_H
#define MEP_PASCAL_LSP_WORKSPACE_H

#include "pascal_lsp_document.h"
#include "lsp_workspace_files.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Build the run command for a source filename. */
Str pascal_lsp_run_file_command(StrView path);
void pascal_lsp_run_append_argument(Str *command, StrView arg);

/** Assemble the Free Pascal shell command from platform-resolved paths. */
Str pascal_lsp_run_command(StrView source, StrView stem, size_t key, StrView parent,
                           const StrView *search_dirs, size_t count);

typedef struct PascalWorkspace {
    StrMap index;
    size_t *order;
} PascalWorkspace;

typedef ARRAY(const PascalResolveFile *) PascalWorkspaceFiles;

void pascal_workspace_init(PascalWorkspace *workspace);
void pascal_workspace_free(PascalWorkspace *workspace);
void pascal_workspace_set_roots(PascalWorkspace *workspace, const StrView *roots, size_t count);
void pascal_workspace_index_file(PascalWorkspace *workspace, StrView path);
size_t pascal_workspace_index_size(const PascalWorkspace *workspace);
PascalWorkspaceFiles pascal_workspace_query_files(const PascalWorkspace *workspace, const PascalLspDocument *doc);

#ifdef __cplusplus
}
#endif
#endif
