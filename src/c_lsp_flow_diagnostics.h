#ifndef MEP_C_LSP_FLOW_DIAGNOSTICS_H
#define MEP_C_LSP_FLOW_DIAGNOSTICS_H

#include "c_lsp_binding.h"
#include "c_lsp_diagnostics.h"
#include "c_lsp_types.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef ARRAY(const CNode *) CLspFlowNodes;
typedef struct CLspLabelFlow {
    CLspFlowNodes labels, jumps;
} CLspLabelFlow;

typedef struct CLspUndeclared {
    CLspFlowNodes occurrences;
    StrMap counts;
} CLspUndeclared;

void c_lsp_check_switch(CLspDiags *diags, const CNode *statement);
void c_lsp_labels_begin(CLspLabelFlow *flow, const CNode *function);
void c_lsp_labels_goto(CLspLabelFlow *flow, const CNode *statement);
void c_lsp_labels_report(CLspDiags *diags, const CLspLabelFlow *flow, const StrMap *mentioned);
void c_lsp_labels_free(CLspLabelFlow *flow);

void c_lsp_undeclared_init(CLspUndeclared *pending);
void c_lsp_undeclared_add(CLspUndeclared *pending, const StrMap *mentioned, const CNode *node);
void c_lsp_undeclared_flush(CLspDiags *diags, const CLspUndeclared *pending);
void c_lsp_undeclared_free(CLspUndeclared *pending);

// Order is an optional permutation of indices in the scope map.
void c_lsp_report_unused_locals(CLspDiags *diags, CLspBindings *bindings, const StrMap *scope,
                                const StrMap *mentioned, const size_t *order);
void c_lsp_report_unused_file_scope(CLspDiags *diags, CLspBindings *bindings, const StrMap *mentioned);

void c_lsp_check_returns(CLspDiags *diags, const CNode *function, const CLspTypes *types,
                         const CLspScopes *scopes, const CLspBindings *bindings);
void c_lsp_check_discarded_expression(CLspDiags *diags, const CNode *expression, const CLspScopes *scopes);

#ifdef __cplusplus
}
#endif
#endif
