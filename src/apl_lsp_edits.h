#ifndef MEP_APL_LSP_EDITS_H
#define MEP_APL_LSP_EDITS_H

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct AplLspFormatEdit {
    bool has_edit;
    int line, col, end_line, end_col;
    Str new_text;
    Str error;
} AplLspFormatEdit;

/** @brief Formats document lines, returning a single edit, no change, or an error.
 * The caller frees the result with apl_lsp_format_edit_free.
 */
AplLspFormatEdit apl_lsp_format_edit(const StrView *lines, size_t count, int width);
void apl_lsp_format_edit_free(AplLspFormatEdit *edit);

#ifdef __cplusplus
}
#endif
#endif
