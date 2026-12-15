#ifndef MEP_R_LSP_DIAGNOSTICS_H
#define MEP_R_LSP_DIAGNOSTICS_H

#include "r_lsp_scope.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum { R_DIAG_ERROR = 1, R_DIAG_WARNING = 2, R_DIAG_INFORMATION = 3, R_DIAG_HINT = 4 } RDiagnosticSeverity;

typedef struct {
    RLexRange range;
    RDiagnosticSeverity severity;
    const char *code;
    Str message;
} RDiagnostic;

typedef ARRAY(RDiagnostic) RDiagnostics;

typedef struct {
    Str name;
    RLexRange range;
    bool call;
} RUnknownName;

typedef struct {
    RDiagnostics items, equals;
    ARRAY(RUnknownName) unknown;
    size_t arrow_assignments;
    bool opaque_environment;
} RAnalysisDiagnostics;

void r_lsp_diagnostic_add(RDiagnostics *out, RLexRange range, RDiagnosticSeverity severity,
                          const char *code, Str message);
void r_lsp_unresolved_name(RAnalysisDiagnostics *state, StrView name, RLexRange range, bool call, bool valid_parse);
void r_lsp_assignment_hint(RAnalysisDiagnostics *state, StrView op, RLexRange range, bool in_condition);
void r_lsp_analysis_diagnostics_finish(RAnalysisDiagnostics *state, const RScopeTable *table, bool valid_parse);
void r_lsp_analysis_diagnostics_free(RAnalysisDiagnostics *state);
int r_lsp_edit_distance(StrView a, StrView b, int limit);

StrView r_lsp_roxygen_tag(StrView text, size_t *column);
RDiagnostics r_lsp_local_diagnostics(const RAst *ast, const StrView *lines, size_t count);
void r_lsp_diagnostics_free(RDiagnostics *diagnostics);

#ifdef __cplusplus
}
#endif
#endif
