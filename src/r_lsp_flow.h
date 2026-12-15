#ifndef MEP_R_LSP_FLOW_H
#define MEP_R_LSP_FLOW_H

#include "r_lsp_diagnostics.h"

#ifdef __cplusplus
extern "C" {
#endif

bool r_lsp_check_condition(RDiagnostics *out, const RAst *ast, int index, const char *keyword);
int r_lsp_check_block_step(RDiagnostics *out, const RAst *ast, int statement, int previous_stop_line);
void r_lsp_check_namespace(RDiagnostics *out, const RAst *ast, int index);
void r_lsp_check_comparison(RDiagnostics *out, const RAst *ast, int index);
void r_lsp_check_sequence(RDiagnostics *out, const RAst *ast, const StrView *lines, size_t count, int index);
void r_lsp_check_shadow(RDiagnostics *out, StrView name, RLexRange range, RAstKind value_kind);

#ifdef __cplusplus
}
#endif
#endif
