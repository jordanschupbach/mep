#ifndef MEP_NIX_LSP_TEXT_H
#define MEP_NIX_LSP_TEXT_H

#include "base/array.h"
#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct NixLspText {
    StrView source;
    const int *line_starts;  // Starts after LF, with zero as the first entry.
    size_t line_count;
} NixLspText;

typedef struct NixLspTextRange {
    int line, col, end_line, end_col;
} NixLspTextRange;

// Positions are zero-based lines and byte columns.
int nix_lsp_line_at(const int *line_starts, size_t line_count, int offset);
void nix_lsp_position(NixLspText text, int offset, int *line, int *col);
NixLspTextRange nix_lsp_range(NixLspText text, int start, int end);
int nix_lsp_offset(NixLspText text, int line, int col);
StrView nix_lsp_slice(NixLspText text, int start, int end);
Str nix_lsp_one_line(StrView text, size_t limit);
typedef ARRAY(StrView) NixLspLines;
// Split at LF and remove one trailing CR from each line. The views borrow source.
NixLspLines nix_lsp_split_lines(StrView source);
// Joins the document's lines without inserting a final newline.
Str nix_lsp_join_lines(const StrView *lines, size_t count);

#ifdef __cplusplus
}
#endif
#endif
