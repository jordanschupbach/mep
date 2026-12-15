#ifndef MEP_APL_LSP_HOVER_H
#define MEP_APL_LSP_HOVER_H

#include "apl_lsp_analysis.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct AplAnalysisHover {
    bool found;
    AplAnalysisRange range;
    Str text;
} AplAnalysisHover;

/** @brief Returns an owned Markdown hover result. Free its text with str_free.
 * Workspace entries must use the resolve_view of an AplAnalysis.
 */
AplAnalysisHover apl_lsp_hover(const AplAnalysis *doc, const AplResolveDocument *const *workspace, size_t count,
                               int line, int col);
/** @brief Returns owned Markdown for a lookup without a cursor position.
 * The current document may be NULL. Workspace entries must use the resolve_view of an AplAnalysis.
 */
Str apl_lsp_doc_for(StrView query, const AplAnalysis *doc, const AplResolveDocument *const *workspace, size_t count);
Str apl_lsp_analysis_definition_markdown(const AplAnalysis *doc, size_t index);

#ifdef __cplusplus
}
#endif
#endif
