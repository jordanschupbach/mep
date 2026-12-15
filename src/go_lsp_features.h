#ifndef MEP_GO_LSP_FEATURES_H
#define MEP_GO_LSP_FEATURES_H

#include "go_lsp_analysis.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum GoLspCompletionKind {
    GO_LSP_COMPLETION_METHOD = 2,
    GO_LSP_COMPLETION_FUNCTION = 3,
    GO_LSP_COMPLETION_FIELD = 5,
    GO_LSP_COMPLETION_VARIABLE = 6,
    GO_LSP_COMPLETION_CLASS = 7,
    GO_LSP_COMPLETION_INTERFACE = 8,
    GO_LSP_COMPLETION_MODULE = 9,
    GO_LSP_COMPLETION_KEYWORD = 14,
    GO_LSP_COMPLETION_CONSTANT = 21,
    GO_LSP_COMPLETION_STRUCT = 22,
    GO_LSP_COMPLETION_TYPE_PARAM = 25,
} GoLspCompletionKind;

typedef struct GoLspCompletion {
    Str label, detail, documentation;
    GoLspCompletionKind kind;
    int replace_start, replace_end;
} GoLspCompletion;

typedef ARRAY(GoLspCompletion) GoLspCompletionArray;

typedef struct GoLspHoverResult {
    bool found;
    GoLspSourceRange range;
    Str text;
} GoLspHoverResult;

typedef struct GoLspSignature {
    bool found;
    Str label, documentation;
    StrList params;
    int active_param;
} GoLspSignature;

/** @brief Fills an initialized result, replacing any previous data it owns. */
void go_lsp_complete(const GoLspAnalysis *analysis, int line, int col, GoLspCompletionArray *out);
void go_lsp_completions_free(GoLspCompletionArray *out);
void go_lsp_hover(const GoLspAnalysis *analysis, int line, int col, GoLspHoverResult *out);
void go_lsp_hover_free(GoLspHoverResult *out);
void go_lsp_signature(const GoLspAnalysis *analysis, int line, int col, GoLspSignature *out);
void go_lsp_signature_free(GoLspSignature *out);

#ifdef __cplusplus
}
#endif
#endif
