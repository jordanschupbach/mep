#ifndef MEP_BASH_PARSE_SOURCE_H
#define MEP_BASH_PARSE_SOURCE_H

#include <stdbool.h>
#include <stddef.h>

// Lines and byte columns are 0-based. The end of a range is exclusive.
typedef struct BashRange {
    int line, col, end_line, end_col;
} BashRange;

typedef struct BashSourceMap {
    size_t *line_starts;
    size_t line_count;
} BashSourceMap;

/** @brief Allocates the map for the given input line count. Empty input has one line at offset zero. */
void bash_source_map_init(BashSourceMap *map, size_t line_count);
void bash_source_map_free(BashSourceMap *map);
/** @brief Sets a line's starting offset. Set starts in increasing order before querying the map. */
void bash_source_set_line(BashSourceMap *map, size_t line, size_t start);
void bash_source_line_col(const BashSourceMap *map, size_t offset, int *line, int *col);
size_t bash_source_offset(const BashSourceMap *map, int line, int col);
void bash_source_range(const BashSourceMap *map, size_t start, size_t end, BashRange *out);

bool bash_range_contains(const BashRange *range, int line, int col);
bool bash_range_touches(const BashRange *range, int line, int col);

#endif
