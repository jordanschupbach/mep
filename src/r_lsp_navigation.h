#ifndef MEP_R_LSP_NAVIGATION_H
#define MEP_R_LSP_NAVIGATION_H

#include "r_lsp_scope.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    Str path;
    RLexRange range;
    bool found;
} RDefinition;

typedef struct {
    RLexRange range;
    bool write, definition;
} RReference;

typedef ARRAY(RReference) RReferences;

RDefinition r_lsp_definition(const RAst *ast, const RScopeTable *scopes, int line, int col, StrView directory);
RReferences r_lsp_references(const RScopeTable *scopes, int line, int col);
void r_lsp_references_free(RReferences *refs);

#ifdef __cplusplus
}
#endif
#endif
