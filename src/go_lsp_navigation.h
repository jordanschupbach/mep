#ifndef MEP_GO_LSP_NAVIGATION_H
#define MEP_GO_LSP_NAVIGATION_H

#include "go_lsp_analysis.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct GoLspReferenceRange {
    GoLspSourceRange range;
    bool definition;
} GoLspReferenceRange;

typedef ARRAY(GoLspReferenceRange) GoLspReferenceRanges;
typedef ARRAY(GoLspSourceRange) GoLspRenameRanges;

bool go_lsp_definition(const GoLspAnalysis *analysis, int line, int col,
                       GoLspSourceRange *range);
void go_lsp_references(const GoLspAnalysis *analysis, int line, int col,
                       GoLspReferenceRanges *out);
void go_lsp_reference_ranges_free(GoLspReferenceRanges *ranges);

/** @brief Returns the borrowed occurrence if its symbol can be renamed. */
const GoLspRef *go_lsp_prepare_rename(const GoLspAnalysis *analysis, int line, int col);
bool go_lsp_rename(const GoLspAnalysis *analysis, int line, int col, StrView name, GoLspRenameRanges *out, Str *error);
void go_lsp_rename_ranges_free(GoLspRenameRanges *ranges);

typedef enum GoLspOutlineKind {
    GO_LSP_OUTLINE_CLASS = 5,
    GO_LSP_OUTLINE_METHOD = 6,
    GO_LSP_OUTLINE_FIELD = 8,
    GO_LSP_OUTLINE_INTERFACE = 11,
    GO_LSP_OUTLINE_FUNCTION = 12,
    GO_LSP_OUTLINE_VARIABLE = 13,
    GO_LSP_OUTLINE_CONSTANT = 14,
    GO_LSP_OUTLINE_STRUCT = 23,
} GoLspOutlineKind;

typedef struct GoLspOutlineEntry {
    Str name, detail;
    GoLspOutlineKind kind;
    GoLspSourceRange range, selection;
    int parent;
} GoLspOutlineEntry;

typedef struct GoLspFoldRange {
    int start_line, end_line;
    const char *kind;
} GoLspFoldRange;

typedef ARRAY(GoLspOutlineEntry) GoLspOutline;
typedef ARRAY(GoLspFoldRange) GoLspFoldRanges;

void go_lsp_outline(const GoLspAnalysis *analysis, GoLspOutline *out);
void go_lsp_outline_free(GoLspOutline *outline);
void go_lsp_folds(const GoLspAnalysis *analysis, GoLspFoldRanges *out);
void go_lsp_fold_ranges_free(GoLspFoldRanges *ranges);

#ifdef __cplusplus
}
#endif
#endif
