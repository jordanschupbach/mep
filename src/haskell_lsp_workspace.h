#ifndef MEP_HASKELL_LSP_WORKSPACE_H
#define MEP_HASKELL_LSP_WORKSPACE_H

#include "base/map.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef void *(*HaskellWorkspaceExtract)(StrView path, StrView real, StrView text, size_t *declarations);
typedef void (*HaskellWorkspaceRelease)(void *file);
typedef void (*HaskellWorkspaceVisit)(const void *file, void *context);

typedef struct HaskellWorkspace {
    StrMap files;
    size_t *order;
    size_t declarations;
    HaskellWorkspaceExtract extract;
    HaskellWorkspaceRelease release;
} HaskellWorkspace;

Str haskell_workspace_path(StrView path);
Str haskell_workspace_real_path(StrView path);
void haskell_workspace_init(HaskellWorkspace *workspace, HaskellWorkspaceExtract extract, HaskellWorkspaceRelease release);
void haskell_workspace_free(HaskellWorkspace *workspace);
void haskell_workspace_reset(HaskellWorkspace *workspace, StrView extra_paths, const StrView *roots, size_t count);
void haskell_workspace_update(HaskellWorkspace *workspace, StrView path);
void haskell_workspace_visit(const HaskellWorkspace *workspace, StrView exclude_real, HaskellWorkspaceVisit visit, void *context);

#ifdef __cplusplus
}
#endif
#endif
