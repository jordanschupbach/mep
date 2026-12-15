#include "bash_parse_source.h"

#include "base/mem.h"

#include <stdlib.h>

void bash_source_map_init(BashSourceMap *map, size_t line_count) {
    map->line_count = line_count ? line_count : 1;
    map->line_starts = xcalloc(map->line_count, sizeof *map->line_starts);
}

void bash_source_map_free(BashSourceMap *map) {
    free(map->line_starts);
    *map = (BashSourceMap){0};
}

void bash_source_set_line(BashSourceMap *map, size_t line, size_t start) {
    map->line_starts[line] = start;
}

void bash_source_line_col(const BashSourceMap *map, size_t offset, int *line, int *col) {
    size_t low = 1;
    size_t high = map->line_count;
    while (low < high) {
        size_t middle = low + (high - low) / 2;
        if (map->line_starts[middle] <= offset) {
            low = middle + 1;
        } else {
            high = middle;
        }
    }
    size_t index = low - 1;
    *line = (int)index;
    *col = (int)(offset - map->line_starts[index]);
}

size_t bash_source_offset(const BashSourceMap *map, int line, int col) {
    return map->line_starts[(size_t)line] + (size_t)col;
}

void bash_source_range(const BashSourceMap *map, size_t start, size_t end, BashRange *out) {
    bash_source_line_col(map, start, &out->line, &out->col);
    bash_source_line_col(map, end, &out->end_line, &out->end_col);
}

bool bash_range_contains(const BashRange *range, int line, int col) {
    if (line < range->line || line > range->end_line) return false;
    if (line == range->line && col < range->col) return false;
    return line != range->end_line || col < range->end_col;
}

bool bash_range_touches(const BashRange *range, int line, int col) {
    if (line < range->line || line > range->end_line) return false;
    if (line == range->line && col < range->col) return false;
    return line != range->end_line || col <= range->end_col;
}
