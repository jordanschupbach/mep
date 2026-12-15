#ifndef MEP_COBOL_LSP_HOVER_H
#define MEP_COBOL_LSP_HOVER_H

#include "cobol_lsp_nav.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct CobolLspHoverResult {
    bool found;
    Str text;
    CobolLspSpan range;
} CobolLspHoverResult;

CobolLspHoverResult cobol_lsp_hover(const CobolLspSourceDocument *doc, int line, int col);
Str cobol_lsp_item_hover(const CobolLspSourceDocument *doc, size_t unit, const CobolLspUnitItem *item);
Str cobol_lsp_short_doc(const CobolLspUnitItem *item);
StrView cobol_lsp_display_basename(StrView path);

#ifdef __cplusplus
}
#endif
#endif
