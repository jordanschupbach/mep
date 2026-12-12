#include "line_edit.h"

int line_edit_shift_row(int row, int at_row, int count, int line_count, bool inclusive_end) {
    if (count > 0) {
        if (row >= at_row) row += count;
    } else {
        const int removed = -count;
        if (row >= at_row + removed) {
            row += count;  // count already negative
        } else if (row >= at_row) {
            row = inclusive_end ? at_row - 1 : at_row;
        }
    }
    if (row > line_count - 1) row = line_count - 1;
    return row < 0 ? 0 : row;
}

int line_edit_first_differing_row(const StrView *before, size_t before_len, const StrView *after,
                                                size_t after_len) {
    const size_t common = before_len < after_len ? before_len : after_len;
    size_t row = 0;
    while (row < common && sv_eq(before[row], after[row])) row++;
    return (int)row;
}
