#include "parse_state_groups.h"

#include "base/mem.h"
#include "rust_sort_c.h"

static bool split_groups(TsParseStateGroups *groups, size_t *ids, uint8_t *marked,
                         TsParseStateSplit should_split, void *context) {
    bool changed = false;
    for (size_t g = 0; g < groups->len; ++g) {
        TsParseStateIds *group = &groups->items[g];
        TsParseStateIds moved = ARRAY_INIT;
        for (size_t i = 0; i < group->len; ++i) {
            const size_t left = group->items[i];
            if (marked[left]) continue;
            for (size_t j = i + 1; j < group->len; ++j) {
                const size_t right = group->items[j];
                if (!marked[right] && should_split(context, left, right, ids)) {
                    marked[right] = true;
                    array_push(&moved, right);
                }
            }
        }
        if (!moved.len) continue;
        size_t kept = 0;
        for (size_t i = 0; i < group->len; ++i) {
            const size_t state = group->items[i];
            if (!marked[state]) group->items[kept++] = state;
        }
        group->len = kept;
        for (size_t i = 0; i < moved.len; ++i) {
            const size_t state = moved.items[i];
            ids[state] = groups->len;
            marked[state] = false;
        }
        array_push(groups, moved);
        changed = true;
    }
    return changed;
}

void ts_parse_state_groups(const size_t *cores, size_t count, void *context, TsParseStateSplit conflict,
                           TsParseStateSplit successors_differ, TsParseStateGroups *groups, size_t *ids) {
    size_t core_count = 0;
    for (size_t i = 0; i < count; ++i)
        if (cores[i] >= core_count) core_count = cores[i] + 1;
    array_resize(groups, core_count);
    for (size_t i = 0; i < count; ++i) {
        ids[i] = cores[i];
        array_push(&groups->items[cores[i]], i);
    }

    uint8_t *marked = xcalloc(count, sizeof(*marked));
    split_groups(groups, ids, marked, conflict, context);
    while (split_groups(groups, ids, marked, successors_differ, context)) {
    }
    free(marked);
}

void ts_parse_state_groups_free(TsParseStateGroups *groups) {
    for (size_t i = 0; i < groups->len; ++i) array_free(&groups->items[i]);
    array_free(groups);
}

static int64_t descending_size(const size_t *sizes, size_t id) {
    return id <= 1 ? (int64_t)id - 1000000 : -(int64_t)sizes[id];
}

static bool size_less(void *context, size_t left, size_t right) {
    const size_t *sizes = *(const size_t *const *)context;
    return descending_size(sizes, left) < descending_size(sizes, right);
}

size_t ts_order_parse_states(const size_t *sizes, const uint8_t *referenced, size_t count, size_t *order,
                             size_t *new_ids) {
    size_t kept = 0;
    for (size_t i = 0; i < count; ++i) {
        new_ids[i] = SIZE_MAX;
        if (i <= 1 || referenced[i]) order[kept++] = i;
    }
    ts_rust_sort(order, kept, 8, true, size_less, &sizes);
    for (size_t i = 0; i < kept; ++i) new_ids[order[i]] = i;
    return kept;
}
