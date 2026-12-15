#include "nix_lsp_text.h"

static int clamp(int value, int min, int max) {
    if (value < min) return min;
    return value > max ? max : value;
}

int nix_lsp_line_at(const int *starts, size_t count, int offset) {
    size_t lo = 0, hi = count;
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2;
        if (starts[mid] <= offset) lo = mid + 1;
        else hi = mid;
    }
    return lo ? (int)(lo - 1) : 0;
}

void nix_lsp_position(NixLspText text, int offset, int *line, int *col) {
    offset = clamp(offset, 0, (int)text.source.len);
    *line = nix_lsp_line_at(text.line_starts, text.line_count, offset);
    *col = text.line_count ? offset - text.line_starts[*line] : offset;
}

NixLspTextRange nix_lsp_range(NixLspText text, int start, int end) {
    NixLspTextRange range;
    nix_lsp_position(text, start, &range.line, &range.col);
    nix_lsp_position(text, end < start ? start : end, &range.end_line, &range.end_col);
    return range;
}

int nix_lsp_offset(NixLspText text, int line, int col) {
    if (line < 0) return 0;
    if ((size_t)line >= text.line_count) return (int)text.source.len;
    const int start = text.line_starts[line];
    const int next = (size_t)line + 1 < text.line_count ? text.line_starts[line + 1] - 1 : (int)text.source.len;
    return start + clamp(col, 0, next - start);
}

StrView nix_lsp_slice(NixLspText text, int start, int end) {
    start = clamp(start, 0, (int)text.source.len);
    end = clamp(end, start, (int)text.source.len);
    if (end == start) return (StrView){0};
    return sv_sub(text.source, (size_t)start, (size_t)(end - start));
}

Str nix_lsp_one_line(StrView text, size_t limit) {
    const size_t newline = sv_find_char(text, '\n', 0);
    size_t end = newline == SV_NPOS ? text.len : newline;
    while (end && (text.ptr[end - 1] == ' ' || text.ptr[end - 1] == '\t')) --end;
    const bool more = newline != SV_NPOS || end > limit;
    const size_t kept = end > limit ? limit : end;
    Str out = STR_INIT;
    if (kept) str_append(&out, sv_make(text.ptr, kept));
    if (more) str_append(&out, SV_LIT(" …"));
    return out;
}

NixLspLines nix_lsp_split_lines(StrView source) {
    NixLspLines lines = ARRAY_INIT;
    if (!source.ptr) source = SV_LIT("");
    size_t start = 0;
    for (size_t i = 0; i <= source.len; ++i) {
        if (i < source.len && source.ptr[i] != '\n') continue;
        StrView line = sv_sub(source, start, i - start);
        if (line.len && line.ptr[line.len - 1] == '\r') --line.len;
        array_push(&lines, line);
        start = i + 1;
    }
    return lines;
}

Str nix_lsp_join_lines(const StrView *lines, size_t count) {
    Str text = STR_INIT;
    for (size_t i = 0; i < count; ++i) {
        if (i) str_push(&text, '\n');
        str_append(&text, lines[i]);
    }
    return text;
}
