#ifndef MEP_GO_LSP_BIND_H
#define MEP_GO_LSP_BIND_H

#include "go_lsp_diagnostic.h"
#include "go_lsp_scope.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct GoLspBindings {
    const GoLspSource *source;
    GoLspScopes *scopes;
    GoLspSymArray *symbols;
    GoLspRefArray *refs;
    GoLspDiagArray *diagnostics;
    int package_scope, file_scope;
} GoLspBindings;

void go_lsp_bind_ref(GoLspBindings *bindings, int scope, GoAstIdent *id, int symbol,
                     bool write, bool declaration, GoAstNode *selector_base);
int go_lsp_bind_declare(GoLspBindings *bindings, int scope, int ref_scope, GoAstIdent *id,
                        GoLspSymKind kind, GoAstNode *decl, GoAstNode *type, GoAstNode *value, int value_index);
void go_lsp_bind_use(GoLspBindings *bindings, int scope, GoAstIdent *id, bool write);
void go_lsp_bind_import(GoLspBindings *bindings, GoLspImport *import);
void go_lsp_bind_collect_labels(GoLspBindings *bindings, int scope, GoAstNode *node, StrMap *labels);
void go_lsp_bind_check_labels(GoLspBindings *bindings, const StrMap *labels);
/** @brief Returns whether a labelled branch resolved. Emits a reference and reports missing labels. */
bool go_lsp_bind_branch_label(GoLspBindings *bindings, int scope, const GoAstBranchStmt *branch, const StrMap *labels);
void go_lsp_bind_check_diagnostics(GoLspBindings *bindings, const GoLspImports *imports, bool host_build);

#ifdef __cplusplus
}
#endif
#endif
