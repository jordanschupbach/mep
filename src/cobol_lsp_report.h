#ifndef MEP_COBOL_LSP_REPORT_H
#define MEP_COBOL_LSP_REPORT_H

#include "cobol_lsp_nav.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum CobolLspDiagnosticLevel {
    COBOL_LSP_ERROR = 1, COBOL_LSP_WARNING, COBOL_LSP_INFORMATION, COBOL_LSP_HINT,
} CobolLspDiagnosticLevel;

typedef struct CobolLspReport {
    CobolLspSpan range;
    CobolLspDiagnosticLevel severity;
    StrView code;
    Str message;
} CobolLspReport;
typedef ARRAY(CobolLspReport) CobolLspReports;

typedef enum CobolLspOutlineKind {
    COBOL_LSP_OUTLINE_FILE = 1, COBOL_LSP_OUTLINE_MODULE = 2, COBOL_LSP_OUTLINE_FIELD = 8,
    COBOL_LSP_OUTLINE_FUNCTION = 12, COBOL_LSP_OUTLINE_VARIABLE = 13, COBOL_LSP_OUTLINE_CONSTANT = 14,
    COBOL_LSP_OUTLINE_STRUCT = 23,
} CobolLspOutlineKind;

typedef struct CobolLspOutlineItem {
    StrView name;
    Str detail;
    CobolLspOutlineKind kind;
    CobolLspSpan range, selection;
    int parent;
} CobolLspOutlineItem;
typedef ARRAY(CobolLspOutlineItem) CobolLspOutline;

typedef struct CobolLspFoldRange {
    int start_line, end_line;
    bool comment;
} CobolLspFoldRange;
typedef ARRAY(CobolLspFoldRange) CobolLspFoldRanges;

CobolLspReports cobol_lsp_diagnostics(const CobolLspSourceDocument *doc);
Str cobol_lsp_format_diagnostic(StrView path, CobolLspSpan range, CobolLspDiagnosticLevel severity,
                                StrView message, StrView code);
bool cobol_lsp_diagnostic_fails(CobolLspDiagnosticLevel severity);
void cobol_lsp_reports_free(CobolLspReports *reports);

CobolLspOutline cobol_lsp_symbols(const CobolLspSourceDocument *doc);
void cobol_lsp_outline_free(CobolLspOutline *outline);
CobolLspFoldRanges cobol_lsp_folds(const CobolLspSourceDocument *doc);

#ifdef __cplusplus
}
#endif
#endif
