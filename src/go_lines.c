// Physical Go source positions. Copyright 2009 The Go Authors.
// BSD-style license; the full notice is in go_parse.c.
#include "go_lines.h"

void go_line_offsets_collect(StrView source, GoLineOffsets *offsets) {
    array_clear(offsets);
    array_push(offsets, 0);
    for (size_t i = 1; i < source.len; ++i) {
        if (source.ptr[i - 1] == '\n') array_push(offsets, (int)i);
    }
}

int go_line_of_offset(const int *starts, size_t count, int offset) {
    size_t lo = 0;
    size_t hi = count;
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2;
        if (starts[mid] <= offset) lo = mid + 1;
        else hi = mid;
    }
    return (int)lo;
}

int go_line_start(const int *starts, size_t count, int line) {
    if (line < 1 || (size_t)line > count) return 0;
    return starts[line - 1] + 1;
}

GoSourcePosition go_line_position(const int *starts, size_t count, int pos) {
    if (pos <= 0) return (GoSourcePosition){0};
    const int offset = pos - 1;
    const int line = go_line_of_offset(starts, count, offset);
    if (line == 0) return (GoSourcePosition){0};
    return (GoSourcePosition){offset, line, offset - starts[line - 1] + 1};
}

GoSourcePosition go_line_position_bounded(const int *starts, size_t count, int size, int pos) {
    if (pos <= 0 || pos - 1 > size) return (GoSourcePosition){0};
    const GoSourcePosition physical = go_line_position(starts, count, pos);
    return physical.line ? physical : (GoSourcePosition){pos - 1, 1, pos};
}

size_t go_line_merge(int *starts, size_t count, int line) {
    if (line < 1 || (size_t)line >= count) return count;
    const size_t next = (size_t)line;
    memmove(starts + next, starts + next + 1, (count - next - 1) * sizeof *starts);
    return count - 1;
}
