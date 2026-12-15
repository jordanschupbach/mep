#ifndef MEP_OCTAVE_LSP_DIAGNOSTICS_H
#define MEP_OCTAVE_LSP_DIAGNOSTICS_H

#include "octave_lsp_ranges.h"
#include "octave_lsp_scope.h"

#ifdef __cplusplus
extern "C" {
#endif

enum { OCTAVE_LSP_ERROR = 1, OCTAVE_LSP_WARNING = 2, OCTAVE_LSP_INFORMATION = 3, OCTAVE_LSP_HINT = 4 };

typedef struct OctaveLspDiagnosticInput {
    StrView source;
    const StrView *lines;
    size_t line_count;
    const int *line_starts;
    size_t line_start_count;
    StrView error;
    int error_line, error_col, error_tok;
    const OctaveTokenBuffer *original_tokens;
    const OctaveTokenBuffer *tokens;
    const OctaveAst *nodes;
    const OctaveLspScopes *analysis;
} OctaveLspDiagnosticInput;

typedef struct OctaveLspNativeDiagnostic {
    OctaveLspRange range;
    int severity;
    const char *code;
    Str message;
    bool unnecessary;
} OctaveLspNativeDiagnostic;

typedef ARRAY(OctaveLspNativeDiagnostic) OctaveLspDiagnosticsList;

void octave_lsp_diagnostics(const OctaveLspDiagnosticInput *input, OctaveLspDiagnosticsList *out);
void octave_lsp_diagnostics_free(OctaveLspDiagnosticsList *out);
void octave_lsp_format_diagnostic(StrView path, OctaveLspRange const *range, int severity, StrView message,
                                  StrView code, Str *out);
bool octave_lsp_diagnostic_fails(int severity);

#ifdef __cplusplus
}
#endif
#endif
