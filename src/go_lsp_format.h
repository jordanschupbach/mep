#ifndef MEP_GO_LSP_FORMAT_H
#define MEP_GO_LSP_FORMAT_H

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct GoLspFormatRange {
    int line;
    int col;
    int end_line;
    int end_col;
} GoLspFormatRange;

/** @brief Computes the replacement over changed lines using byte columns. */
GoLspFormatRange go_lsp_format_edit(const StrView *original, size_t count, StrView formatted, Str *replacement);

/** @brief Formats the source. Returns true with a replacement if it changes, or false with error on failure. */
bool go_lsp_format_lines(const StrView *lines, size_t count, GoLspFormatRange *range, Str *replacement, Str *error);

#ifdef __cplusplus
}
#endif

#endif
