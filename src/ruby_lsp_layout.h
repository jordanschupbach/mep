#ifndef MEP_RUBY_LSP_LAYOUT_H
#define MEP_RUBY_LSP_LAYOUT_H

#include "ruby_lsp_source.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct { int start, end; bool comment; } RubyFoldRange;
typedef ARRAY(RubyFoldRange) RubyFoldRanges;
typedef struct {
    bool changed;
    int line, col, end_line, end_col;
    Str text;
} RubyFormatEdit;

RubyFoldRanges ruby_lsp_fold_ranges(TSNode root, const StrView *lines, size_t count);
void ruby_lsp_fold_ranges_free(RubyFoldRanges *folds);
RubyFormatEdit ruby_lsp_format_edit(const StrView *lines, size_t count, int width, Str *error);

#ifdef __cplusplus
}
#endif
#endif
