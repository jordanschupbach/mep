#ifndef MEP_NIX_LSP_RESOLVE_H
#define MEP_NIX_LSP_RESOLVE_H

#include "base/array.h"
#include "base/map.h"
#include "nix_lsp_builtins.h"
#include "nix_parse_ast.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum NixScopeKind {
    NIX_SCOPE_LET, NIX_SCOPE_REC, NIX_SCOPE_LAMBDA, NIX_SCOPE_WITH, NIX_SCOPE_GLOBAL,
} NixScopeKind;

typedef enum NixDefKind {
    NIX_DEF_LET, NIX_DEF_REC, NIX_DEF_ARG, NIX_DEF_FORMAL, NIX_DEF_BUILTIN,
} NixDefKind;

typedef struct NixScope {
    NixScopeKind kind;
    StrMap vars;  // name -> NixDef *
    NixAstNode *node;
    struct NixScope *up;
    int start, end;
    bool with_used;
} NixScope;

typedef struct NixDeclSite {
    int start, end;
} NixDeclSite;

typedef struct NixDef {
    NixDefKind kind;
    StrView name;
    int name_start, name_end;
    ARRAY(NixDeclSite) decl_sites;
    NixAstNode *value, *owner;
    int binding_start;
    NixAstAttrDefKind attr_kind;
    ARRAY(int) uses;
    const NixLspBuiltin *builtin;
    NixScope *scope;
} NixDef;

typedef struct NixUse {
    NixAstNode *var;  // NULL for an implicit use
    int start, end, nix_offset;
    NixDef *def;     // NULL if dynamic or undefined
    bool dynamic, inherit_use;
    NixScope *scope;
} NixUse;

typedef struct NixUndefined {
    int offset, use;
} NixUndefined;

typedef struct NixLspIndex {
    Arena arena;
    ARRAY(NixScope *) scopes;
    ARRAY(NixDef *) defs;
    ARRAY(NixUse) uses;
    ARRAY(NixAstNode *) uris;
    ARRAY(NixAstNode *) withs;
    ARRAY(NixAstNode *) lets;
    ARRAY(NixAstNode *) rec_sets;
    ARRAY(NixUndefined) undefined;
    IntMap scope_of;    // node -> scope
    IntMap use_of_var;  // variable node -> use index
} NixLspIndex;

// Result borrows names and nodes from the supplied parse tree.
NixLspIndex *nix_lsp_resolve(NixAstNode *root, int source_size);
void nix_lsp_index_free(NixLspIndex *index);
NixScope *nix_lsp_scope_of(const NixLspIndex *index, const NixAstNode *node);
const NixUse *nix_lsp_use_of(const NixLspIndex *index, const NixAstNode *node);
NixDef *nix_lsp_scope_find(const NixScope *scope, StrView name);

#ifdef __cplusplus
}
#endif
#endif
