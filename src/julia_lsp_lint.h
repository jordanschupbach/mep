#ifndef MEP_JULIA_LSP_LINT_H
#define MEP_JULIA_LSP_LINT_H

#include "julia_lsp_diagnostics.h"
#include "julia_lsp_navigation.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct JuliaLspLintArgument {
    int scope, variable;
} JuliaLspLintArgument;

typedef struct JuliaLspSoftAssignment {
    int node, scope;
    Str name;
} JuliaLspSoftAssignment;

typedef struct JuliaLspLintFacts {
    ARRAY(JuliaLspLintArgument) arguments;
    ARRAY(int) unused_type_params;
    ARRAY(JuliaLspSoftAssignment) soft_assignments;
    StrMap maybe_defined;
} JuliaLspLintFacts;

void julia_lsp_lint_facts_init(JuliaLspLintFacts *facts);
void julia_lsp_lint_facts_free(JuliaLspLintFacts *facts);
void julia_lsp_lint_add_arguments(JuliaLspLintFacts *facts, int scope, const int *vars, size_t count);
void julia_lsp_lint_add_type_param(JuliaLspLintFacts *facts, int var);
void julia_lsp_lint_add_soft_assignment(JuliaLspLintFacts *facts, int node, int scope, StrView name);
void julia_lsp_lint_run(const JuliaLspNavigation *nav, const JuliaLspLintFacts *facts, JuliaLspDiagnosticsStore *store);

void julia_lsp_prebind_locals(const JuliaLspSyntax *syntax, StrView text, JuliaLspScopes *scopes,
                             JuliaLspVariables *vars, JuliaLspLintFacts *facts,
                             int node, int scope, bool permit_soft_scope_warning);

#ifdef __cplusplus
}
#endif
#endif
