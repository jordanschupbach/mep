#ifndef MEP_GO_LSP_FLOW_H
#define MEP_GO_LSP_FLOW_H

#include "go_lsp_diagnostic.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct GoLspBranchContext {
    GoAstNodeKind kind;
    const GoAstIdent *label;
} GoLspBranchContext;

typedef enum GoLspFall {
    GO_LSP_FALL_NONE,
    GO_LSP_FALL_OK,
    GO_LSP_FALL_FINAL,
    GO_LSP_FALL_TYPE_SWITCH,
} GoLspFall;

size_t go_lsp_flow_statement_count(const GoAstNodeArray *list);
bool go_lsp_flow_unreachable(GoAstNode *statement, const GoAstNode *next);
void go_lsp_flow_check_return(GoLspDiagArray *diags, const GoLspSource *source,
                              const GoAstFuncType *type, const GoAstBlockStmt *body);
void go_lsp_flow_check_literals(GoLspDiagArray *diags, const GoLspSource *source, GoAstNode *node);
void go_lsp_flow_check_self_assign(GoLspDiagArray *diags, const GoLspSource *source, const GoAstAssignStmt *assign);
/** @brief Checks placement after the resolver has confirmed any target label exists. */
void go_lsp_flow_check_branch(GoLspDiagArray *diags, const GoLspSource *source, const GoAstBranchStmt *branch,
                              GoLspFall fall, const GoLspBranchContext *contexts, size_t count);

#ifdef __cplusplus
}
#endif

#endif
