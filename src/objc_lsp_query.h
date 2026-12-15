#ifndef MEP_OBJC_LSP_QUERY_H
#define MEP_OBJC_LSP_QUERY_H

#include "objc_lsp_extract.h"
#include "objc_lsp_navigation.h"
#include "objc_lsp_presentation.h"
#include "objc_lsp_signature.h"
#include "objc_lsp_syntax.h"
#include "objc_lsp_stream.h"
#include "objc_lsp_workspace.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct ObjcQuery {
    const ObjcWorkspaceIndex *workspace;
    ObjcWorkspaceDeclView document;
    const ObjcWorkspaceDeclView *imports;
    size_t import_count;
    const void *builtin;
    const ObjcParsedSource *source;
} ObjcQuery;

typedef bool (*ObjcQueryVisit)(const ObjcExtractDecl *decl, StrView path, bool builtin, void *context);

void objc_query_named(const ObjcQuery *query, StrView name, ObjcQueryVisit visit, void *context);
void objc_query_members(const ObjcQuery *query, StrView owner, ObjcQueryVisit visit, void *context);
StrView objc_query_enclosing_class(const ObjcQuery *query, int line, int col);
ObjcExpr objc_query_expression(const ObjcQuery *query);
ObjcTypeLookup objc_query_types(const ObjcQuery *query);
ObjcNavTarget objc_query_resolve(const ObjcQuery *query, int token, bool locations);
ObjcNavLookup objc_query_navigation(const ObjcQuery *query);

int objc_query_token_at(const ObjcQuery *query, int line, int col);
Str objc_query_documentation(const ObjcQuery *query, StrView name);
void objc_query_complete(const ObjcQuery *query, int line, int col, ObjcCompletionEmit emit, void *context);
ObjcSignature objc_query_signature(const ObjcQuery *query, int line, int col);
Str objc_query_hover(const ObjcQuery *query, int line, int col, ObjcNavRange *range);
// Row strings are borrowed for the duration of the call.
typedef void (*ObjcOutlineEmit)(const ObjcOutlineLine *row, void *context);
void objc_query_outline(const ObjcQuery *query, ObjcOutlineEmit emit, void *context);
ObjcSymbols objc_query_symbols(const ObjcQuery *query);
ObjcFoldRanges objc_query_folds(const ObjcQuery *query);

#ifdef __cplusplus
}

#endif
#endif
