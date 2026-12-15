#ifndef MEP_FISH_LSP_SOURCE_H
#define MEP_FISH_LSP_SOURCE_H

#include "fish_parse_check.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct FishLspSourceView {
    const char32_t *text;
    size_t len;
    const size_t *byte_offsets;
    const size_t *line_starts;
    size_t line_count;
} FishLspSourceView;

size_t fish_lsp_source_offset(FishLspSourceView source, int line, int column);
void fish_lsp_source_position(FishLspSourceView source, size_t offset, int *line, int *column);
FishCheckRange fish_lsp_syntax_range(FishLspSourceView source, size_t start, size_t len);
Str fish_lsp_plain_word(FishCheckText raw, bool *plain);
Str fish_lsp_fish_check(StrView input, StrView path);
Str fish_lsp_render_diagnostic(StrView path, int line, int col, int severity, StrView message, StrView code);
bool fish_lsp_diagnostic_fails(int severity);

#ifdef __cplusplus
}
#endif
#endif
