#ifndef MEP_FORTRAN_LSP_SCOPE_H
#define MEP_FORTRAN_LSP_SCOPE_H

#include "fortran_lsp_outline.h"
#include "fortran_lsp_name_index.h"
#include "fortran_lsp_use.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct FortranScopeStmt {
    StrView name, prefix;
    int first_line, end_line;
} FortranScopeStmt;

typedef struct FortranScopeEntry {
    FortranStmtKind kind;
    StrView name;
    int construct, parent, first_line, last_line;
    bool interface_body, opaque_use;
} FortranScopeEntry;

typedef struct FortranScopeSource {
    const void *ctx;
    size_t construct_count, stmt_count;
    int line_count;
    FortranOutlineConstruct (*construct)(const void *ctx, size_t index);
    FortranScopeStmt (*stmt)(const void *ctx, int index);
    int (*stmt_construct)(const void *ctx, size_t index);
} FortranScopeSource;

typedef struct FortranScopeFlags {
    bool implicit_none, has_implicit, opaque_use;
} FortranScopeFlags;

typedef struct FortranScopeBounds {
    int first_line, last_line;
} FortranScopeBounds;

typedef struct FortranModelScope {
    int construct, parent, first_line, last_line;
    FortranStmtKind kind;
    Str name;
    FortranNameIndex names;
    FortranUses uses;
    bool opaque_use, implicit_none, has_implicit, is_interface_body, default_private;
} FortranModelScope;

typedef struct FortranModelScopes {
    ARRAY(FortranModelScope) records;
    ARRAY(int) by_construct, by_statement;
    FortranNameIndex modules, types;
} FortranModelScopes;

void fortran_model_scopes_init(FortranModelScopes *scopes);
void fortran_model_scope_add(FortranModelScopes *scopes, int index, const FortranScopeEntry *entry);
void fortran_model_scope_map(FortranModelScopes *scopes, size_t constructs, size_t statements);
void fortran_model_scopes_free(FortranModelScopes *scopes);

typedef struct FortranModelComment {
    StrView line, text;
    int row, column;
} FortranModelComment;

typedef struct FortranModelBuildOps {
    void (*declare)(void *ctx, int statement, int scope);
    FortranModelComment (*comment)(void *ctx, size_t index);
    void (*trailing_doc)(void *ctx, int row, StrView text);
    void (*seal_indexes)(void *ctx);
    void (*resolve)(void *ctx);
    void (*lints)(void *ctx);
} FortranModelBuildOps;

void fortran_build_model(const FortranScopeSource *source, size_t comment_count, FortranModelScopes *scopes,
                         const FortranModelBuildOps *ops, void *ctx);

void fortran_build_scopes(const FortranScopeSource *source, int *by_construct, int *by_stmt,
                          void (*emit)(void *ctx, int index, const FortranScopeEntry *scope), void *ctx);
int fortran_scope_at_line(const void *ctx, size_t count, int line,
                          FortranScopeBounds (*bounds)(const void *ctx, size_t index));
FortranScopeFlags fortran_scope_inherit(FortranScopeFlags scope, FortranScopeFlags host);
bool fortran_scope_trailing_doc(StrView line, int column, StrView comment);

#ifdef __cplusplus
}
#endif
#endif
