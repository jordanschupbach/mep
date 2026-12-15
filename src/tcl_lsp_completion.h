#ifndef MEP_TCL_LSP_COMPLETION_H
#define MEP_TCL_LSP_COMPLETION_H

#include "tcl_lsp_index.h"
#include "tcl_lsp_vocab_lookup.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    const TclLspApi *const *functions, *const *variables;
    size_t function_count, variable_count;
} TclLspCompletionOrder;

typedef struct {
    StrView label, detail, documentation;
    Str owned_detail;
    int kind;
} TclLspCompletionRow;

typedef ARRAY(TclLspCompletionRow) TclLspCompletionRows;

typedef struct {
    TclLspCompletionRows rows;
    int start, end;
} TclLspCompletionResult;

void tcl_lsp_complete(const StrView *lines, const int *starts, size_t count, const TclLspScopes *scopes,
                      const TclLspVarIndex *vars, const TclLspRecords *records, TclLspCompletionOrder order,
                      int line, int col, TclLspCompletionResult *out);
void tcl_lsp_completion_free(TclLspCompletionResult *result);

#ifdef __cplusplus
}
#endif

#endif
