#ifndef MEP_TCL_LSP_ANALYZE_H
#define MEP_TCL_LSP_ANALYZE_H

#include "tcl_lsp_lint.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    StrView source;
    TclLspScopes *scopes;
    TclLspVarIndex *variables;
    TclLspLint *lint;
    TclLspSpans *functions, *folds;
    const int *line_starts;
    size_t line_count;
    Str *report;
    TclLspRecords *records;
    TclLspProcIndex *procs;
    int class_context, symbol_parent, class_record;
    StrView class_name;
    StrList class_variables;
} TclLspAnalysis;

void tcl_lsp_analyze_run(TclLspAnalysis *analysis);
void tcl_lsp_analyze_script(TclLspAnalysis *analysis, int start, int end, bool nested,
                            int scope, int depth, const char *kind);
void tcl_lsp_analyze_substitutions(TclLspAnalysis *analysis, const TclParseToken *tokens, size_t count,
                                   size_t word, int scope, int depth);
void tcl_lsp_analyze_script_arg(TclLspAnalysis *analysis, const TclParseToken *tokens, size_t count,
                               const TclLspWord *word, int scope, int depth);
void tcl_lsp_analyze_expr_arg(TclLspAnalysis *analysis, const TclParseToken *tokens, size_t count,
                             const TclLspWord *word, int scope, int depth);
void tcl_lsp_analyze_fold(TclLspAnalysis *analysis, int start, int end);

#ifdef __cplusplus
}
#endif

#endif
