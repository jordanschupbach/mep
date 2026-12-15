#ifndef MEP_C_LSP_QUERY_H
#define MEP_C_LSP_QUERY_H

#include "c_lsp_cursor.h"
#include "c_lsp_include.h"
#include "c_lsp_diagnostics.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct CLspQuery {
    CAstFrontend frontend;
    CNode *unit;
    ARRAY(CNode *) headers;
    CLspScopes scopes;
    CLspBindings bindings;
    CLspTypes types;
    StrMap macros;
    CLspIncludes includes;
    CLspCursorRegions regions;
} CLspQuery;

void c_lsp_query_init(CLspQuery *query, const StrView *lines, size_t count, StrView directory);
void c_lsp_query_init_with_diagnostics(CLspQuery *query, const StrView *lines, size_t count, StrView directory,
                                       CLspDiags *diags);
void c_lsp_query_register_local_tags(CLspQuery *query, const CNode *declaration);
void c_lsp_query_free(CLspQuery *query);
void c_lsp_query_locals(CLspQuery *query, CPos position);
const CAstFrontendDirective *c_lsp_query_directive(const CLspQuery *query, int line);
const CLspBinding *c_lsp_query_lookup(const CLspQuery *query, StrView name);

typedef struct CLspDefinitionResult {
    Str path;
    CPos position;
    bool found;
} CLspDefinitionResult;

void c_lsp_definition(const StrView *lines, size_t count, CPos cursor, StrView directory, CLspDefinitionResult *out);
void c_lsp_definition_free(CLspDefinitionResult *result);

typedef struct CLspHoverResult {
    Str text;
    int line, start, end;
    bool found;
} CLspHoverResult;

void c_lsp_hover(const StrView *lines, size_t count, CPos cursor, CLspHoverResult *out);
void c_lsp_hover_free(CLspHoverResult *hover);

#ifdef __cplusplus
}
#endif
#endif
