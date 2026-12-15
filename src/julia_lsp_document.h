#ifndef MEP_JULIA_LSP_DOCUMENT_H
#define MEP_JULIA_LSP_DOCUMENT_H

#include "julia_lsp_lint.h"

struct JuliaWireDocument {
    JuliaLspSource source;
    JuliaLspSyntax syntax;
    JuliaLspScopes scopes;
    JuliaLspVariables vars;
    JuliaLspOccurrences occs;
    JuliaLspDiagnosticsStore diags;
    Str path;
    JuliaLspPackages packages;
};

#ifdef __cplusplus
extern "C" {
#endif

void julia_lsp_analyze_document(JuliaWireDocument *document, JuliaLspLintFacts *facts);

#ifdef __cplusplus
}
#endif

#endif
