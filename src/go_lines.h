#ifndef MEP_GO_LINES_H
#define MEP_GO_LINES_H

#include "base/array.h"
#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef ARRAY(int) GoLineOffsets;

typedef struct GoSourcePosition {
    int offset;
    int line;
    int column;
} GoSourcePosition;

typedef struct GoLineTable {
    int *starts;
    size_t count;
    int size;
} GoLineTable;

/** @brief Replaces the array with the zero-based byte offsets of physical line starts. */
void go_line_offsets_collect(StrView source, GoLineOffsets *offsets);
/** @brief Returns the 1-based line containing offset, or 0 before the first start. */
int go_line_of_offset(const int *starts, size_t count, int offset);
/** @brief Returns a 1-based position for the start of line, or 0 for an invalid line. */
int go_line_start(const int *starts, size_t count, int line);
/** @brief Reports the physical position without imposing an end-of-file limit. */
GoSourcePosition go_line_position(const int *starts, size_t count, int pos);
/** @brief Reports a physical position within a file, including its EOF position. */
GoSourcePosition go_line_position_bounded(const int *starts, size_t count, int size, int pos);
/** @brief Removes the start of the line after line, returning the remaining count. */
size_t go_line_merge(int *starts, size_t count, int line);

#ifdef __cplusplus
}
#endif

#endif
