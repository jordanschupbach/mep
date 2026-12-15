#ifndef MEP_GAP_LSP_FORMAT_H
#define MEP_GAP_LSP_FORMAT_H

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct GapLspFormatEdit {
    int line, col, end_line, end_col;
    Str text;
} GapLspFormatEdit;

/* Returns true when there is a replacement. On refusal, sets error when supplied. */
bool gap_lsp_format_edit(const StrView *lines, size_t count, GapLspFormatEdit *edit, Str *error);

#ifdef __cplusplus
}
#endif
#endif
