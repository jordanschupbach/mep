#ifndef MEP_TCL_LSP_LINT_H
#define MEP_TCL_LSP_LINT_H

#include "tcl_lsp_index.h"
#include "tcl_lsp_walk.h"

#ifdef __cplusplus
extern "C" {
#endif

StrView tcl_lsp_var_base(StrView name);
bool tcl_lsp_local_name(StrView name);
size_t tcl_lsp_lint_value_argument(StrView command, StrView label, size_t count);
bool tcl_lsp_lint_missing_dollar(StrView name, int start, const TclLspVarSite *sites, size_t count);
bool tcl_lsp_lint_unused(StrView text, int start, int end, StrView name,
                         const TclLspVarSite *sites, size_t count);
bool tcl_lsp_lint_arity_visible(bool shadowed, bool extended, StrView code, StrView subcommand);
void tcl_lsp_lint_subcommand_message(Str *out, StrView word, const StrView *options, size_t count);
void tcl_lsp_lint_wrong_args_message(Str *out, StrView usage);
void tcl_lsp_lint_missing_dollar_message(Str *out, StrView name);
void tcl_lsp_lint_unused_message(Str *out, StrView name);

typedef enum TclLspDiagSeverity {
    TCL_LSP_DIAG_ERROR = 1,
    TCL_LSP_DIAG_WARNING,
    TCL_LSP_DIAG_INFO,
    TCL_LSP_DIAG_HINT,
} TclLspDiagSeverity;

typedef struct TclLspDiagRow {
    int start, end;
    TclLspDiagSeverity severity;
    Str code, message;
    bool unnecessary;
} TclLspDiagRow;

typedef struct TclLspLint TclLspLint;

TclLspLint *tcl_lsp_lint_new(void);
void tcl_lsp_lint_free(TclLspLint *lint);
void tcl_lsp_lint_add(TclLspLint *lint, int start, int end, TclLspDiagSeverity severity,
                     StrView code, StrView message, bool unnecessary);
void tcl_lsp_lint_syntax(TclLspLint *lint, StrView source, int position, StrView message);
void tcl_lsp_lint_shadow(TclLspLint *lint, StrView name);
void tcl_lsp_lint_extend(TclLspLint *lint, StrView name);
void tcl_lsp_lint_defer(TclLspLint *lint, StrView command, StrView subcommand,
                        int start, int end, TclLspDiagSeverity severity, StrView code, StrView message);
void tcl_lsp_lint_finish(TclLspLint *lint);
TclLspDiagRow *tcl_lsp_lint_rows(const TclLspLint *lint, size_t *count);
void tcl_lsp_lint_format(Str *out, StrView path, int line, int col, TclLspDiagSeverity severity,
                        StrView code, StrView message);
bool tcl_lsp_lint_fails(TclLspDiagSeverity severity);

void tcl_lsp_lint_command(TclLspLint *lint, const TclLspVarIndex *vars, const TclLspScopes *scopes,
                          int scope, StrView name, const TclLspArgument *args, size_t count);
void tcl_lsp_lint_finish_variables(TclLspLint *lint, const TclLspVarIndex *vars,
                                   const TclLspScopes *scopes, StrView source);

#ifdef __cplusplus
}
#endif

#endif
