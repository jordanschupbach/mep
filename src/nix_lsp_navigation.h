#ifndef MEP_NIX_LSP_NAVIGATION_H
#define MEP_NIX_LSP_NAVIGATION_H

#include "nix_lsp_resolve.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef bool (*NixNodeVisitor)(NixAstNode *node, void *context);

// The visitor can prune the current node's descendants by returning false.
void nix_lsp_walk(NixAstNode *root, NixNodeVisitor visitor, void *context);
NixAstNode *nix_lsp_var_at(NixAstNode *root, int offset);
NixDef *nix_lsp_decl_at(const NixLspIndex *index, int offset);

typedef struct NixOccurrence {
    int start, end;
    bool declaration;
} NixOccurrence;

typedef ARRAY(NixOccurrence) NixOccurrences;

typedef struct NixRenameTarget {
    bool found;
    int start, end;
    StrView name;  // borrows from the index
} NixRenameTarget;

NixAstNode *nix_lsp_static_attrs(const NixLspIndex *index, NixAstNode *expression);
NixAstNode *nix_lsp_attrs_before(const NixLspIndex *index, const NixAstNode *selection, size_t count,
                                bool reject_dynamic);
NixOccurrences nix_lsp_definition(const NixLspIndex *index, NixAstNode *root, int offset);
NixOccurrences nix_lsp_references(const NixLspIndex *index, NixAstNode *root, int offset);
NixRenameTarget nix_lsp_prepare_rename(const NixLspIndex *index, NixAstNode *root, int offset);
// On success the return value owns an array of edit ranges. On a rejected
// rename it is empty and error receives a message.
NixOccurrences nix_lsp_rename(const NixLspIndex *index, NixAstNode *root, int offset, StrView name,
                             const int *line_starts, size_t line_count, Str *error);
void nix_lsp_occurrences_free(NixOccurrences *occurrences);

#ifdef __cplusplus
}
#endif
#endif
