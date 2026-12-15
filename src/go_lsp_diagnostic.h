#ifndef MEP_GO_LSP_DIAGNOSTIC_H
#define MEP_GO_LSP_DIAGNOSTIC_H

#include "go_lsp_source.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum GoLspDiagSeverity {
    GO_LSP_DIAG_ERROR = 1,
    GO_LSP_DIAG_WARNING = 2,
    GO_LSP_DIAG_INFORMATION = 3,
    GO_LSP_DIAG_HINT = 4,
} GoLspDiagSeverity;

typedef struct GoLspDiag {
    GoLspSourceRange range;
    GoLspDiagSeverity severity;
    Str code, message;
    bool unnecessary, deprecated;
} GoLspDiag;

typedef ARRAY(GoLspDiag) GoLspDiagArray;

void go_lsp_diags_free(GoLspDiagArray *diags);
void go_lsp_diag_push(GoLspDiagArray *diags, GoLspSourceRange range, GoLspDiagSeverity severity,
                      StrView code, StrView message, bool unnecessary, bool deprecated);
/** @brief Replaces semantic diagnostics with parser errors on damaged trees, then orders by source position. */
void go_lsp_diags_finish(GoLspDiagArray *diags, const GoLspSource *source);
/** @brief Writes the diagnostic in --lint format, replacing out. */
void go_lsp_diag_format(Str *out, StrView path, GoLspSourceRange range, int severity,
                        StrView code, StrView message);
bool go_lsp_diag_fails(int severity);

#ifdef __cplusplus
}
#endif
#endif
