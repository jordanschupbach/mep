#include "render_table.h"

#include "base/sort.h"

static size_t hash_action(TsParseActionView action) {
    size_t hash = action.kind * 7919;
    if (action.kind == TS_PARSE_SHIFT) return hash + action.state * 31 + action.is_repetition;
    if (action.kind == TS_PARSE_REDUCE)
        return hash + (action.symbol.index * 8 + action.symbol.kind) * 17 + action.child_count +
               (size_t)action.dynamic_precedence * 13 + action.production_id * 101;
    return hash;
}

static bool same_action(TsParseActionView a, TsParseActionView b) {
    if (a.kind != b.kind) return false;
    if (a.kind == TS_PARSE_SHIFT) return a.state == b.state && a.is_repetition == b.is_repetition;
    if (a.kind != TS_PARSE_REDUCE) return true;
    return a.symbol.kind == b.symbol.kind && a.symbol.index == b.symbol.index && a.child_count == b.child_count &&
           a.dynamic_precedence == b.dynamic_precedence && a.production_id == b.production_id;
}

static bool same_list(TsRenderActionList a, TsRenderActionList b, TsReadRenderAction read) {
    if (a.count != b.count || a.reusable != b.reusable) return false;
    for (size_t i = 0; i < a.count; ++i)
        if (!same_action(read(a.actions, i), read(b.actions, i))) return false;
    return true;
}

void ts_render_actions_init(TsRenderActions *actions, TsReadRenderAction read) {
    *actions = (TsRenderActions){.read = read};
    intmap_init(&actions->by_hash, sizeof(size_t));
    ts_render_action_id(actions, (TsRenderActionList){0});
}

void ts_render_actions_free(TsRenderActions *actions) {
    intmap_free(&actions->by_hash);
    array_free(&actions->entries);
}

size_t ts_render_action_id(TsRenderActions *actions, TsRenderActionList list) {
    size_t hash = list.reusable;
    for (size_t i = 0; i < list.count; ++i) hash = hash * 1000003 + hash_action(actions->read(list.actions, i));
    size_t *head = intmap_put(&actions->by_hash, hash, NULL);
    for (size_t i = *head; i; i = actions->entries.items[i - 1].next) {
        const TsRenderActionEntry *entry = &actions->entries.items[i - 1];
        if (same_list(list, entry->list, actions->read)) return entry->offset;
    }
    const size_t offset = actions->next_offset;
    array_push(&actions->entries, ((TsRenderActionEntry){list, offset, *head}));
    *head = actions->entries.len;
    actions->next_offset += 1 + list.count;
    return offset;
}

size_t ts_render_dense_prefix(const size_t *row_sizes, size_t count, size_t symbols) {
    const size_t threshold = symbols / 2 < 64 ? symbols / 2 : 64;
    size_t dense = 0;
    while (dense < count && (dense <= 1 || row_sizes[dense] > threshold)) ++dense;
    return dense;
}

static int compare_size(size_t left, size_t right) { return (left > right) - (left < right); }

static int compare_cell(const void *left, const void *right, void *context) {
    (void)context;
    const TsRenderCell *a = left, *b = right;
    if (a->is_goto != b->is_goto) return compare_size(a->is_goto, b->is_goto);
    if (a->value != b->value) return compare_size(a->value, b->value);
    if (a->symbol.kind != b->symbol.kind) return compare_size(a->symbol.kind, b->symbol.kind);
    return compare_size(a->symbol.index, b->symbol.index);
}

static int compare_bucket(const void *left, const void *right, void *context) {
    (void)context;
    const TsRenderBucket *a = left, *b = right;
    if (a->count != b->count) return compare_size(a->count, b->count);
    if (a->is_goto != b->is_goto) return compare_size(a->is_goto, b->is_goto);
    return compare_size(a->value, b->value);
}

size_t ts_render_small_row(TsRenderCell *cells, size_t count, TsRenderBuckets *buckets) {
    array_clear(buckets);
    sort_stable(cells, count, sizeof(*cells), compare_cell, NULL);
    for (size_t start = 0; start < count;) {
        const TsRenderCell cell = cells[start];
        size_t end = start + 1;
        while (end < count && cells[end].is_goto == cell.is_goto && cells[end].value == cell.value) ++end;
        array_push(buckets, ((TsRenderBucket){start, end - start, cell.value, cell.is_goto}));
        start = end;
    }
    sort_stable(buckets->items, buckets->len, sizeof(*buckets->items), compare_bucket, NULL);
    return 1 + 2 * buckets->len + count;
}

void ts_render_buckets_free(TsRenderBuckets *buckets) { array_free(buckets); }
