#ifndef MEP_LSP_WORKSPACE_FILES_H
#define MEP_LSP_WORKSPACE_FILES_H

#include <stdint.h>

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct LspWorkspaceScanOptions {
    bool (*accept_file)(StrView name);
    const char *const *excluded;
    size_t excluded_count;
    int64_t time_limit_ns;
} LspWorkspaceScanOptions;

/** Discover matching sources below normalized roots, preserving root precedence. */
StrList lsp_workspace_scan_files(const StrView *roots, size_t count, const LspWorkspaceScanOptions *options);
/** Append matching files below a single directory using a fresh traversal budget. */
void lsp_workspace_scan_directory(const Str *directory, StrList *out, const LspWorkspaceScanOptions *options,
                                  size_t max_entries, int max_depth, size_t max_files);
/** Split a colon-separated search path and omit empty entries. */
StrList lsp_workspace_split_search_path(const char *path);
/** Make a path absolute and lexically normalized, without resolving symlinks. */
Str lsp_workspace_normalize_path(StrView path);
/** Resolve a path for file identity, falling back to the given spelling. */
Str lsp_workspace_real_path(StrView path);

#ifdef __cplusplus
}
#endif
#endif
