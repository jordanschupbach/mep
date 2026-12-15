#ifndef MEP_OCAML_LSP_DIAGNOSTICS_H
#define MEP_OCAML_LSP_DIAGNOSTICS_H

#include "ocaml_lsp_document.h"
#include "ocaml_lsp_resolve.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum OcamlDiagnosticSeverity {
    OCAML_DIAGNOSTIC_ERROR = 1,
    OCAML_DIAGNOSTIC_WARNING = 2,
    OCAML_DIAGNOSTIC_INFORMATION = 3,
    OCAML_DIAGNOSTIC_HINT = 4,
} OcamlDiagnosticSeverity;

typedef struct OcamlDiagnostic {
    TSPoint start, end;
    OcamlDiagnosticSeverity severity;
    const char *code;
    Str message;
    bool unnecessary, deprecated;
} OcamlDiagnostic;

typedef ARRAY(OcamlDiagnostic) OcamlDiagnostics;

OcamlDiagnostics ocaml_lsp_diagnostics(const OcamlDocument *document, const OcamlResolveScope *scope);
void ocaml_lsp_diagnostics_free(OcamlDiagnostics *diagnostics);
bool ocaml_lsp_diagnostic_fails(OcamlDiagnosticSeverity severity);
Str ocaml_lsp_format_diagnostic(StrView path, int line, int column, OcamlDiagnosticSeverity severity,
                               StrView message, StrView code);

#ifdef __cplusplus
}
#endif
#endif
