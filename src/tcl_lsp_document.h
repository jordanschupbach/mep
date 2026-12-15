#ifndef MEP_TCL_LSP_DOCUMENT_H
#define MEP_TCL_LSP_DOCUMENT_H

#include "tcl_lsp_analyze.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef ARRAY(int) TclLspLineStarts;

typedef struct TclLspDocumentState {
    Str path, text;
    TclLspWordViews lines;
    TclLspLineStarts line_starts;
    TclLspScopes *scopes;
    TclLspVarIndex *variables;
    TclLspProcIndex *procs;
    TclLspRecords *records;
    TclLspLint *lint;
    TclLspSpans functions, folds;
} TclLspDocumentState;

TclLspDocumentState *tcl_lsp_document_new(const StrView *lines, size_t count, StrView path);
void tcl_lsp_document_free(TclLspDocumentState *doc);
void tcl_lsp_document_report(StrView text, Str *report);
void *tcl_lsp_document_load_defs(StrView path, const StrList *input);

#ifdef __cplusplus
}
#endif

#endif
