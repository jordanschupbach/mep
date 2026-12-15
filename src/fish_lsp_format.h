#ifndef MEP_FISH_LSP_FORMAT_H
#define MEP_FISH_LSP_FORMAT_H

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct FishLspFormatEdit {
    bool found;
    int line, col, end_line, end_col;
    Str replacement, error;
} FishLspFormatEdit;

FishLspFormatEdit fish_lsp_format_lines(const StrView *lines, size_t count);
void fish_lsp_format_edit_free(FishLspFormatEdit *edit);

#ifdef __cplusplus
}
#endif
#endif
