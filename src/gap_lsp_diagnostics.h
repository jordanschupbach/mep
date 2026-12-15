#ifndef MEP_GAP_LSP_DIAGNOSTICS_H
#define MEP_GAP_LSP_DIAGNOSTICS_H

#include "gap_lsp_navigation.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct GapNativeDiagnostic {
    GapNativeRange range;
    int severity;
    StrView code, message;
    bool unnecessary;
} GapNativeDiagnostic;

typedef bool (*GapContextContains)(const void *context, StrView name);
typedef void (*GapDiagnosticEmit)(void *out, GapNativeDiagnostic diagnostic);

/* Diagnostic views are valid until the callback returns. */
void gap_lsp_diagnostics(const GapNativeParse *parse, const GapBindings *bindings, bool opaque,
                         GapContextContains contains, const void *context, GapDiagnosticEmit emit, void *out);
Str gap_lsp_format_diagnostic(StrView path, GapNativeDiagnostic diagnostic);
bool gap_lsp_diagnostic_fails(int severity);

#ifdef __cplusplus
}
#endif
#endif
