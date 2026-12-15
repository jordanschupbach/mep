#ifndef MEP_NIX_LSP_DIAGNOSTICS_H
#define MEP_NIX_LSP_DIAGNOSTICS_H

#include "nix_lsp_resolve.h"
#include "nix_lsp_text.h"
#include "nix_parse.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum NixDiagnosticSeverity {
    NIX_DIAGNOSTIC_ERROR = 1,
    NIX_DIAGNOSTIC_WARNING = 2,
    NIX_DIAGNOSTIC_INFO = 3,
    NIX_DIAGNOSTIC_HINT = 4,
} NixDiagnosticSeverity;

typedef struct NixDiagnostic {
    NixLspTextRange range;
    NixDiagnosticSeverity severity;
    StrView code, message;
    bool unnecessary, deprecated;
} NixDiagnostic;

typedef struct NixDiagnostics {
    Arena arena;
    ARRAY(NixDiagnostic) items;
} NixDiagnostics;

// Diagnostic text belongs to the result or borrows from parse and index.
NixDiagnostics nix_lsp_diagnostics(NixLspText text, const NixParseResult *parse, const NixLspIndex *index);
void nix_lsp_diagnostics_free(NixDiagnostics *diagnostics);
bool nix_lsp_diagnostic_fails(NixDiagnosticSeverity severity);
Str nix_lsp_format_diagnostic(StrView path, const NixDiagnostic *diagnostic);

#ifdef __cplusplus
}
#endif
#endif
