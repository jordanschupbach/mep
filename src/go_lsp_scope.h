#ifndef MEP_GO_LSP_SCOPE_H
#define MEP_GO_LSP_SCOPE_H

#include "base/array.h"
#include "base/map.h"
#include "go_ast_nodes.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum GoLspSymKind {
    GO_LSP_SYM_VAR,
    GO_LSP_SYM_CONST,
    GO_LSP_SYM_TYPE,
    GO_LSP_SYM_FUNC,
    GO_LSP_SYM_METHOD,
    GO_LSP_SYM_FIELD,
    GO_LSP_SYM_PARAM,
    GO_LSP_SYM_RESULT,
    GO_LSP_SYM_IMPORT,
    GO_LSP_SYM_LABEL,
    GO_LSP_SYM_TYPE_PARAM,
    GO_LSP_SYM_TYPE_SWITCH,
} GoLspSymKind;

typedef struct GoLspSym {
    Str name;
    GoLspSymKind kind;
    GoAstPos pos;
    GoAstNode *decl, *type, *value;
    int value_index;  // result index of a multi-value rhs, or -1 when 1:1
    bool range_key, range_value;
    int scope;
    bool local, used;
    Str import_path;  // import path or, for methods and fields, the owning type
    GoAstCommentGroup *doc;
} GoLspSym;

typedef ARRAY(GoLspSym) GoLspSymArray;

GoLspSym go_lsp_sym_init(GoLspSymKind kind);
void go_lsp_symbols_free(GoLspSymArray *symbols);
/** @brief Appends a symbol, copying its name and import path. AST pointers are borrowed. */
int go_lsp_symbol_push(GoLspSymArray *symbols, GoLspSym symbol, StrView name, StrView import_path);

typedef struct GoLspScope {
    int parent;
    GoAstPos start, end;
    StrMap names;
} GoLspScope;

typedef ARRAY(GoLspScope) GoLspScopes;

void go_lsp_scopes_free(GoLspScopes *scopes);
int go_lsp_scope_push(GoLspScopes *scopes, int parent, GoAstPos start, GoAstPos end);
/** @brief Finds the innermost scope covering pos, falling back to the file scope. */
int go_lsp_scope_at(const GoLspScopes *scopes, int file_scope, GoAstPos pos);
/** @brief Finds a declaration in this block, returning -1 if absent. */
int go_lsp_scope_get(const GoLspScope *scope, StrView name);
void go_lsp_scope_set(GoLspScope *scope, StrView name, int symbol);
/** @brief Finds the first declaration in this block or an ancestor. */
int go_lsp_scope_lookup(const GoLspScopes *scopes, int block, StrView name);

/** @brief Finds a declaration visible at pos, skipping locals declared later. */
int go_lsp_scope_lookup_at(const GoLspScopes *scopes, const GoLspSymArray *symbols, int file_scope,
                           StrView name, GoAstPos pos);

#ifdef __cplusplus
}
#endif

#endif
