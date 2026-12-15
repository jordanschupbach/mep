#ifndef RUST_LSP_WORKSPACE_H
#define RUST_LSP_WORKSPACE_H

#include "rust_lsp_index_scan.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    size_t entries;
    int64_t deadline_ns;
} RustWorkspaceBudget;

RustWorkspaceBudget rust_workspace_budget(void);
void rust_workspace_scan(StrView root, StrList* files, RustWorkspaceBudget* budget);

/* Returned paths and package lists own their storage. Canonicalization is lexical. */
Str rust_workspace_absolute(StrView path);
Str rust_workspace_find_manifest(StrView directory);
Str rust_workspace_outer_manifest_dir(StrView directory);
StrList rust_workspace_collect_packages(StrView manifest_directory);

typedef struct RustWorkspaceIndex RustWorkspaceIndex;
typedef bool (*RustWorkspaceFileSink)(void* context, StrView file);

RustWorkspaceIndex* rust_workspace_index_create(void);
void rust_workspace_index_free(RustWorkspaceIndex* index);
bool rust_workspace_index_reset(RustWorkspaceIndex* index, const StrView* roots, size_t count,
                               RustWorkspaceFileSink sink, void* context);
bool rust_workspace_index_ensure(RustWorkspaceIndex* index, StrView file,
                                RustWorkspaceFileSink sink, void* context);
void rust_workspace_index_changed(RustWorkspaceIndex* index);
unsigned rust_workspace_index_generation(const RustWorkspaceIndex* index);

bool rust_workspace_has_file(const RustWorkspaceIndex* index, StrView path);
/* Load a file into the cache. Existing records are replaced only after successful extraction. */
bool rust_workspace_index_file(RustWorkspaceIndex* index, StrView path, StrView crate, StrView module);
typedef ARRAY(const RustIndexedFile*) RustWorkspaceIndexedFiles;
/* Free the array storage with array_free. Records borrow from the workspace. */
RustWorkspaceIndexedFiles rust_workspace_indexed_files(const RustWorkspaceIndex* index);

#ifdef __cplusplus
}
#endif

#endif
