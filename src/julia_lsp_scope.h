#ifndef MEP_JULIA_LSP_SCOPE_H
#define MEP_JULIA_LSP_SCOPE_H

#include "base/array.h"
#include "base/map.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum JuliaLspScopeKind {
    JL_SCOPE_MODULE, JL_SCOPE_FUNCTION, JL_SCOPE_SOFT, JL_SCOPE_LET, JL_SCOPE_STRUCT, JL_SCOPE_MACRO,
} JuliaLspScopeKind;

typedef struct JuliaLspScope {
    JuliaLspScopeKind kind;
    int parent, module, node;
    uint32_t b, e;
    StrMap names, declared_globals;
    bool opaque, bare, has_eval;
    StrList usings, unknown_usings;
} JuliaLspScope;

typedef ARRAY(JuliaLspScope) JuliaLspScopes;

int julia_lsp_scope_add(JuliaLspScopes *scopes, JuliaLspScopeKind kind, int parent, int node, uint32_t begin, uint32_t end);
void julia_lsp_scopes_free(JuliaLspScopes *scopes);
int julia_lsp_scope_at(const JuliaLspScopes *scopes, uint32_t byte);
int julia_lsp_scope_binding(const JuliaLspScope *scope, StrView name);
void julia_lsp_scope_bind(JuliaLspScope *scope, StrView name, int variable);
int julia_lsp_scope_lookup(const JuliaLspScopes *scopes, int scope, StrView name);
void julia_lsp_scope_mark_eval(JuliaLspScopes *scopes, int scope);
bool julia_lsp_scope_uses(const StrList *usings, StrView name);

#ifdef __cplusplus
}
#endif

#endif
