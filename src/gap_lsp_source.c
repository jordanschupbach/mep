#include "gap_lsp_source.h"

void gap_lsp_position(const GapScanner *source, uint32_t offset, int *line, int *column) {
    int row = gap_scan_line(source, offset);
    *line = row;
    *column = (int)(offset - source->line_starts.items[row]);
}

uint32_t gap_lsp_offset(const GapScanner *source, int line, int column, size_t line_length) {
    if (line < 0) return 0;
    if ((size_t)line >= source->line_starts.len) return (uint32_t)source->text.len;
    size_t col = column < 0 ? 0 : (size_t)column;
    if (col > line_length) col = line_length;
    return source->line_starts.items[line] + (uint32_t)col;
}

int gap_lsp_token_at(const GapCursor *cursor, uint32_t offset) {
    size_t lo = 0, hi = cursor->tokens.len;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (cursor->tokens.items[mid].begin <= offset) lo = mid + 1;
        else hi = mid;
    }
    if (!lo) return -1;
    const GapScanToken *token = &cursor->tokens.items[lo - 1];
    return token->kind != GAP_TOKEN_Eof && offset <= token->end ? (int)(lo - 1) : -1;
}

bool gap_lsp_plain_string(StrView spelling, StrView *value) {
    if (spelling.len < 2 || spelling.ptr[0] != '"' || spelling.ptr[spelling.len - 1] != '"' ||
        sv_starts_with(spelling, SV_LIT("\"\"\""))) return false;
    StrView body = sv_sub(spelling, 1, spelling.len - 2);
    if (sv_find_char(body, '\\', 0) != SV_NPOS || sv_find_char(body, '\n', 0) != SV_NPOS) return false;
    *value = body;
    return true;
}

StrView gap_lsp_line_text(const GapScanner *source, int line) {
    if (line < 0 || (size_t)line >= source->line_starts.len) return (StrView){0};
    size_t start = source->line_starts.items[line];
    size_t next = (size_t)line + 1;
    size_t end = next < source->line_starts.len ? source->line_starts.items[next] - 1 : source->text.len;
    return sv_sub(source->text, start, end - start);
}
