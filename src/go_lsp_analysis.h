#ifndef MEP_GO_LSP_ANALYSIS_H
#define MEP_GO_LSP_ANALYSIS_H

#include "go_lsp_bind.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct GoLspAnalysis {
    GoLspSource source;
    GoLspSymArray syms;
    GoLspRefArray refs;
    GoLspScopes scopes;
    GoLspImports imports;
    GoLspDiagArray diagnostics;
    int file_scope;
} GoLspAnalysis;

/** @brief Parses and analyzes borrowed source lines, initializing an owned document. */
void go_lsp_analysis_init(GoLspAnalysis *analysis, const StrView *lines, size_t count, StrView path);
void go_lsp_analysis_free(GoLspAnalysis *analysis);

#ifdef __cplusplus
}
#endif
#endif
