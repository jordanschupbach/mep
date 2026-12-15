#ifndef MEP_APL_LSP_ANALYSIS_H
#define MEP_APL_LSP_ANALYSIS_H

#include "apl_lsp_diagnostics.h"
#include "apl_lsp_resolve.h"
#include "base/array.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct AplAnalysisRange { int line, col, end_line, end_col; } AplAnalysisRange;

typedef struct AplAnalysisDefinition {
    AplDefinitionKind kind;
    Str name, qualified, header, result, left, right, left_operand, right_operand, doc;
    bool left_optional, shy_result;
    StrList locals, labels;
    AplAnalysisRange range, selection;
    int parent, owner;
} AplAnalysisDefinition;

typedef struct AplAnalysisDiagnostic {
    AplAnalysisRange range;
    AplDiagnosticSeverity severity;
    const char *code;
    Str message;
} AplAnalysisDiagnostic;

typedef struct AplAnalysisFold { int first, last; bool comment; } AplAnalysisFold;
typedef struct AplAnalysisDfn { AplAnalysisRange range; int definition; } AplAnalysisDfn;

typedef struct AplAnalysis {
    size_t references;
    StrList lines;
    Str path;
    AplTokens *tokens;
    ARRAY(AplAnalysisDefinition) definitions;
    ARRAY(AplAnalysisDiagnostic) diagnostics;
    ARRAY(AplAnalysisFold) folds;
    ARRAY(AplAnalysisDfn) dfns;
    ARRAY(AplResolveDefinition) resolve_definitions;
    AplResolveDocument resolve_view;
} AplAnalysis;

/** @brief Analyzes and owns a copy of the input lines and path. */
AplAnalysis *apl_lsp_analyze(const StrView *lines, size_t count, StrView path);
/** @brief Acquires another ownership reference to this immutable analysis. */
AplAnalysis *apl_lsp_analysis_retain(AplAnalysis *analysis);
/** @brief Releases an ownership reference, freeing the analysis after the last one. */
void apl_lsp_analysis_free(AplAnalysis *analysis);

#ifdef __cplusplus
}
#endif
#endif
