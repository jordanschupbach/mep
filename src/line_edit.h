#ifndef MEP_LINE_EDIT_H
#define MEP_LINE_EDIT_H

// The two pieces of arithmetic every "keep this anchored to its text"
// bookkeeper in the editor needs: how one row moves when whole lines are
// inserted or removed, and how to recover that (at_row, count) when all
// you have is the line vector before and after.
//
// Marks (Editor::ShiftMarksForLineEdit) and folds (folds.h's
// ShiftFoldList) are the two consumers; both used to carry their own copy
// of the first rule, and neither had the second at all -- which is why an
// undo left both of them pointing at rows the text had moved out from
// under. Header-only and std-only so it can be unit-tested windowlessly
// (mep-fold-test).
//
// Decorations deliberately do *not* share this: they drop outright when
// their row is deleted rather than collapsing to the deletion point (see
// Editor::ShiftDecorationsForLineEdit), because a stale highlight over
// surviving text is worse than no highlight.

#include <stdbool.h>
#include <stddef.h>

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Where `row` lands after `count` lines are inserted (count > 0) or
 * removed (count < 0) at `at_row`, clamped to the `line_count` rows there
 * are afterwards. A row inside a removed range collapses to `at_row`, or to
 * the row before it when `inclusive_end` (a range's end should not slide
 * down onto the text after the deletion).
 */
int line_edit_shift_row(int row, int at_row, int count, int line_count, bool inclusive_end);

/** @brief The first row at which `before` and `after` differ (the shorter length if one is a prefix). */
int line_edit_first_differing_row(const StrView *before, size_t before_len, const StrView *after,
                                                size_t after_len);

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
#include <string>
#include <vector>

#include "base/cxx_shim.h"

inline int ShiftRowForLineEdit(int row, int at_row, int count, int line_count, bool inclusive_end = false) {
    return line_edit_shift_row(row, at_row, count, line_count, inclusive_end);
}

inline int FirstDifferingRow(const std::vector<std::string> &before, const std::vector<std::string> &after) {
    const std::vector<StrView> b = mepc::views(before), a = mepc::views(after);
    return line_edit_first_differing_row(b.data(), b.size(), a.data(), a.size());
}
#endif

#endif  // MEP_LINE_EDIT_H
