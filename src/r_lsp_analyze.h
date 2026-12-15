#ifndef MEP_R_LSP_ANALYZE_H
#define MEP_R_LSP_ANALYZE_H

#include "r_lsp_diagnostics.h"

#ifdef __cplusplus
extern "C" {
#endif

void r_lsp_analyze(const RAst *ast, const StrView *lines, size_t count, StrView directory, bool check_files,
                   RScopeTable *scopes, RAnalysisDiagnostics *diagnostics);

#ifdef __cplusplus
}
#endif
#endif
