#ifndef MEP_GAP_LSP_SOURCE_H
#define MEP_GAP_LSP_SOURCE_H

#include "gap_cursor.h"

#ifdef __cplusplus
extern "C" {
#endif

void gap_lsp_position(const GapScanner *source, uint32_t offset, int *line, int *column);
uint32_t gap_lsp_offset(const GapScanner *source, int line, int column, size_t line_length);
int gap_lsp_token_at(const GapCursor *cursor, uint32_t offset);
StrView gap_lsp_line_text(const GapScanner *source, int line);
bool gap_lsp_plain_string(StrView spelling, StrView *value);

#ifdef __cplusplus
}
#endif
#endif
