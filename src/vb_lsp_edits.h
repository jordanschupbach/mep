#ifndef MEP_VB_LSP_EDITS_H
#define MEP_VB_LSP_EDITS_H

#include "base/array.h"
#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct VbLspFormatEdit {
    int line, end_col;
    Str new_text;
} VbLspFormatEdit;

typedef ARRAY(VbLspFormatEdit) VbLspFormatEdits;

/* Appends edits on success. On failure, sets error and leaves edits alone. */
bool vb_lsp_format_edits(const StrView *lines, size_t count, int indent,
                         int first_line, int last_line, VbLspFormatEdits *edits, Str *error);
void vb_lsp_format_edits_free(VbLspFormatEdits *edits);

#ifdef __cplusplus
}
#endif

#endif
