#include "treesitter_edit.h"

#include <stdlib.h>

static TSPoint advance_point(TSPoint point, StrView text, size_t from, size_t to) {
    for (size_t i = from; i < to; i++) {
        if (text.ptr[i] == '\n') {
            point.row++;
            point.column = 0;
        } else {
            point.column++;
        }
    }
    return point;
}

TSInputEdit mep_ts_compute_edit(StrView old_text, StrView new_text) {
    size_t common = old_text.len < new_text.len ? old_text.len : new_text.len;
    size_t prefix = 0;
    while (prefix < common && old_text.ptr[prefix] == new_text.ptr[prefix]) prefix++;

    size_t old_end = old_text.len, new_end = new_text.len;
    while (old_end > prefix && new_end > prefix && old_text.ptr[old_end - 1] == new_text.ptr[new_end - 1]) {
        old_end--;
        new_end--;
    }

    TSPoint start = advance_point((TSPoint){0}, old_text, 0, prefix);
    return (TSInputEdit){
        .start_byte = (uint32_t)prefix,
        .old_end_byte = (uint32_t)old_end,
        .new_end_byte = (uint32_t)new_end,
        .start_point = start,
        .old_end_point = advance_point(start, old_text, prefix, old_end),
        .new_end_point = advance_point(start, new_text, prefix, new_end),
    };
}

MepTsRowRanges mep_ts_changed_rows(const TSTree *edited, const TSTree *current, TSInputEdit edit) {
    MepTsRowRanges ranges = {0};
    array_push(&ranges, ((MepTsRowRange){edit.start_point.row, edit.new_end_point.row}));
    uint32_t count;
    TSRange *changed = ts_tree_get_changed_ranges(edited, current, &count);
    for (uint32_t i = 0; i < count; i++) {
        array_push(&ranges, ((MepTsRowRange){changed[i].start_point.row, changed[i].end_point.row}));
    }
    free(changed);
    return ranges;
}

void mep_ts_expand_query_rows(MepTsRowRanges *ranges, const TSQuery *query, TSNode root) {
    if (!query) return;
    TSQueryCursor *cursor = ts_query_cursor_new();
    for (size_t i = 0; i < ranges->len; i++) {
        MepTsRowRange *range = &ranges->items[i];
        ts_query_cursor_set_point_range(cursor, (TSPoint){range->first, 0}, (TSPoint){range->last + 1, 0});
        ts_query_cursor_exec(cursor, query, root);
        TSQueryMatch match;
        while (ts_query_cursor_next_match(cursor, &match)) {
            if (!match.capture_count) continue;
            TSNode node = match.captures[0].node;
            uint32_t first = ts_node_start_point(node).row, last = ts_node_end_point(node).row;
            if (first < range->first) range->first = first;
            if (last > range->last) range->last = last;
        }
    }
    ts_query_cursor_delete(cursor);
}

static int compare_rows(const void *a, const void *b) {
    const MepTsRowRange *lhs = a, *rhs = b;
    if (lhs->first != rhs->first) return lhs->first < rhs->first ? -1 : 1;
    return (lhs->last > rhs->last) - (lhs->last < rhs->last);
}

size_t mep_ts_merge_rows(MepTsRowRanges *ranges, size_t row_count) {
    if (!row_count) {
        ranges->len = 0;
        return 0;
    }
    if (ranges->len > 1) qsort(ranges->items, ranges->len, sizeof(*ranges->items), compare_rows);
    size_t kept = 0;
    for (size_t i = 0; i < ranges->len; i++) {
        MepTsRowRange range = ranges->items[i];
        if (range.last >= row_count) range.last = (uint32_t)(row_count - 1);
        if (range.last < range.first) continue;
        if (kept && (uint64_t)range.first <= (uint64_t)ranges->items[kept - 1].last + 1) {
            if (range.last > ranges->items[kept - 1].last) ranges->items[kept - 1].last = range.last;
        } else {
            ranges->items[kept++] = range;
        }
    }
    ranges->len = kept;
    size_t affected = 0;
    for (size_t i = 0; i < kept; i++) affected += (size_t)ranges->items[i].last - ranges->items[i].first + 1;
    return affected;
}

size_t mep_ts_previous_row(TSInputEdit edit, size_t row, size_t previous_count) {
    if (row >= edit.start_point.row) {
        if (row <= edit.new_end_point.row) return SIZE_MAX;
        row = row - edit.new_end_point.row + edit.old_end_point.row;
    }
    return row < previous_count ? row : SIZE_MAX;
}
