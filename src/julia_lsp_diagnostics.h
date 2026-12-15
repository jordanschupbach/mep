#ifndef MEP_JULIA_LSP_DIAGNOSTICS_H
#define MEP_JULIA_LSP_DIAGNOSTICS_H

#include "julia_lsp_syntax.h"
#include "julia_lsp_wire.h"
#include "julia_parse.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct JuliaLspDiagnosticsStore {
    ARRAY(JuliaWireDiagnostic) items;
    Arena strings;
    bool syntax_errors;
} JuliaLspDiagnosticsStore;

Str julia_lsp_first_syntax_error(StrView text);
void julia_lsp_diagnostics_init(JuliaLspDiagnosticsStore *store);
void julia_lsp_diagnostics_free(JuliaLspDiagnosticsStore *store);
void julia_lsp_diagnostics_parse(JuliaLspDiagnosticsStore *store, const JuliaLspSource *source,
                                 const JuliaDiagnostics *parsed);
void julia_lsp_diagnostic_add(JuliaLspDiagnosticsStore *store, const JuliaLspSource *source,
                              uint32_t begin, uint32_t end, int severity, StrView code, StrView message,
                              bool unnecessary);
void julia_lsp_diagnostics_sort(JuliaLspDiagnosticsStore *store);
void julia_lsp_diagnostics_copy(const JuliaLspDiagnosticsStore *store, JuliaWireResult *result);

#ifdef __cplusplus
}
#endif
#endif
