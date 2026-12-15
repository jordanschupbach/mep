#ifndef MEP_ZIG_LSP_TEXT_H
#define MEP_ZIG_LSP_TEXT_H

#include "base/array.h"
#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct ZigLspSource ZigLspSource;

ZigLspSource *zig_lsp_source_create(const StrView *lines, size_t count);
void zig_lsp_source_free(ZigLspSource *source);
const StrView *zig_lsp_source_lines(const ZigLspSource *source, size_t *count);

typedef struct ZigLspWords {
    ARRAY(StrView) words;
    int replace_start, replace_end;
} ZigLspWords;

/* The views borrow the source. Release the array with array_free. */
ZigLspWords zig_lsp_complete_words(const ZigLspSource *source, int line, int column);

typedef ARRAY(StrView) ZigLspLines;

/* The views borrow text. Release the array with array_free. */
ZigLspLines zig_lsp_split_lines(StrView text);
bool zig_lsp_format_edit(const StrView *lines, size_t count, StrView before, StrView after,
                         int *end_line, int *end_column);
Str zig_lsp_format_error(int line, StrView message);
Str zig_lsp_join_lines(const StrView *lines, size_t count);
Str zig_lsp_format_diagnostic(StrView path, int line, int column, int severity, StrView message, StrView code);
bool zig_lsp_diagnostic_fails(int severity);

#ifdef __cplusplus
}
#endif
#endif
