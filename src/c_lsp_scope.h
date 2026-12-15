#ifndef MEP_C_LSP_SCOPE_H
#define MEP_C_LSP_SCOPE_H

#include "base/array.h"
#include "base/map.h"
#include "c_ast_node.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct CLspScopes {
    StrMap globals;
    ARRAY(StrMap) stack;
} CLspScopes;

void c_lsp_scopes_init(CLspScopes *scopes);
void c_lsp_scopes_free(CLspScopes *scopes);
void c_lsp_scope_push(CLspScopes *scopes);
void c_lsp_scope_pop(CLspScopes *scopes);
void c_lsp_scope_bind(CLspScopes *scopes, StrView name, size_t index);
void c_lsp_scope_bind_global(CLspScopes *scopes, StrView name, size_t index);
size_t c_lsp_scope_index(const StrMap *scope, StrView name);
// Caller frees the indices, ordered as published by the language server.
size_t *c_lsp_binding_order(const StrMap *map);
size_t c_lsp_scope_lookup(const CLspScopes *scopes, StrView name);

const CNode *c_lsp_enclosing_function(const CNode *unit, int line);

typedef void (*CLspVisitLocal)(void *context, const CNode *declaration, const CNode *declarator);
// Declaration callback follows the declarators belonging to that declaration.
typedef void (*CLspVisitLocalDeclaration)(void *context, const CNode *declaration);
void c_lsp_visit_locals(const CNode *function, CPos cursor, void *context,
                        CLspVisitLocal visit, CLspVisitLocalDeclaration finish);

#ifdef __cplusplus
}
#endif
#endif
