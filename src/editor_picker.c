#include "editor_picker.h"
#include "base/mem.h"
#include "editor_state.h"

#include <ctype.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

enum {
    MATCH = 16, BOUNDARY = 10, CAMEL = 8, CONSECUTIVE = 12, GAP_OPEN = 3, GAP_EXTEND = 1,
    NO_MATCH = INT_MIN / 2,
};

typedef struct MatchCell {
    int score, from;
} MatchCell;

static int normalized(unsigned char byte, bool smart_case) {
    return smart_case ? byte : tolower(byte);
}

static bool separator(char c) {
    return c == ' ' || c == '\t' || c == '-' || c == '_' || c == '/' || c == '.' || c == ':' || c == ',';
}

static int boundary_bonus(StrView text, int col) {
    unsigned char prev = col > 0 ? (unsigned char)text.ptr[col - 1] : ' ';
    if (separator((char)prev)) return BOUNDARY;
    unsigned char byte = (unsigned char)text.ptr[col];
    return islower(prev) && isupper(byte) ? CAMEL : 0;
}

static bool subsequence(StrView text, StrView query, bool smart_case) {
    size_t matched = 0;
    for (size_t i = 0; i < text.len && matched < query.len; ++i)
        if (normalized((unsigned char)text.ptr[i], smart_case) ==
            normalized((unsigned char)query.ptr[matched], smart_case)) ++matched;
    return matched == query.len;
}

static bool padding(char c) { return c == ' ' || c == '\t'; }

int editor_picker_fuzzy_score(StrView text, StrView query, int *positions) {
    if (!query.len) return 0;
    if (query.len > text.len || text.len > INT_MAX || query.len > (INT_MAX - 6 * MATCH) / (MATCH + CONSECUTIVE) ||
        query.len > SIZE_MAX / sizeof(MatchCell) / text.len) return -1;
    bool smart_case = false;
    for (size_t i = 0; i < query.len && !smart_case; ++i) smart_case = isupper((unsigned char)query.ptr[i]) != 0;
    if (!subsequence(text, query, smart_case)) return -1;

    const int n = (int)text.len;
    const int m = (int)query.len;
    int *bonus = xmalloc(text.len * sizeof *bonus);
    for (int j = 0; j < n; ++j) bonus[j] = boundary_bonus(text, j);

    // Each cell stores the best alignment ending at that byte and its predecessor.
    MatchCell *cells = xmalloc(query.len * text.len * sizeof *cells);
    for (int i = 0; i < m; ++i) {
        MatchCell *row = cells + (size_t)i * text.len;
        const MatchCell *prev = i ? row - text.len : NULL;
        int qc = normalized((unsigned char)query.ptr[i], smart_case);
        int gap_best = NO_MATCH, gap_from = -1;
        for (int j = 0; j < n; ++j) {
            row[j] = (MatchCell){NO_MATCH, -1};
            if (j < i) continue;

            // Roll forward the best predecessor separated by at least one omitted byte.
            if (prev && j >= 2) {
                int candidate = prev[j - 2].score;
                if (gap_best != NO_MATCH) gap_best -= GAP_EXTEND;
                if (candidate != NO_MATCH && candidate - GAP_OPEN > gap_best) {
                    gap_best = candidate - GAP_OPEN;
                    gap_from = j - 2;
                }
            }
            if (normalized((unsigned char)text.ptr[j], smart_case) != qc) continue;
            int b = bonus[j];
            if (!prev) {
                row[j].score = MATCH + b;
                continue;
            }
            if (prev[j - 1].score != NO_MATCH)
                row[j] = (MatchCell){prev[j - 1].score + MATCH + (b > CONSECUTIVE ? b : CONSECUTIVE), j - 1};
            if (gap_best != NO_MATCH && gap_best + MATCH + b > row[j].score)
                row[j] = (MatchCell){gap_best + MATCH + b, gap_from};
        }
    }

    int score = NO_MATCH, end = -1;
    const MatchCell *last = cells + (query.len - 1) * text.len;
    for (int j = m - 1; j < n; ++j) {
        if (last[j].score > score) {
            score = last[j].score;
            end = j;
        }
    }
    int first = end;
    for (int i = m - 1; i >= 0; --i) {
        if (positions) positions[i] = first;
        if (i) first = cells[(size_t)i * text.len + (size_t)first].from;
    }

    int trimmed = n;
    while (trimmed && padding(text.ptr[trimmed - 1])) --trimmed;
    if (end - first + 1 == m && bonus[first] == BOUNDARY) {
        int after = end + 1;
        if (after >= n || separator(text.ptr[after])) score += 3 * MATCH;
        if (first == 0 && after >= trimmed) score += 3 * MATCH;
    }
    score -= trimmed / 16;
    free(cells);
    free(bonus);
    return score > 0 ? score : 0;
}

typedef struct RankedPickerItem {
    size_t index;
    int score;
    bool key_match;
} RankedPickerItem;

static int rank_compare(const void *lhs, const void *rhs) {
    const RankedPickerItem *a = lhs;
    const RankedPickerItem *b = rhs;
    if (a->key_match != b->key_match) return a->key_match ? -1 : 1;
    if (a->score != b->score) return a->score > b->score ? -1 : 1;
    return a->index < b->index ? -1 : a->index > b->index;
}

size_t editor_picker_rank(const PickerMatchText *items, size_t count, StrView query, size_t *order) {
    if (!count) return 0;
    if (!query.len) {
        for (size_t i = 0; i < count; ++i) order[i] = i;
        return count;
    }

    RankedPickerItem *ranked = xcalloc(count, sizeof *ranked);
    size_t matches = 0;
    for (size_t i = 0; i < count; ++i) {
        int score = items[i].key.len ? editor_picker_fuzzy_score(items[i].key, query, NULL) : -1;
        bool key_match = score >= 0;
        if (!key_match) score = editor_picker_fuzzy_score(items[i].display, query, NULL);
        if (score >= 0) ranked[matches++] = (RankedPickerItem){i, score, key_match};
    }
    qsort(ranked, matches, sizeof *ranked, rank_compare);
    for (size_t i = 0; i < matches; ++i) order[i] = ranked[i].index;
    free(ranked);
    return matches;
}

static void picker_finish(const EditorState *state, const PickerInputOps *ops, void *context,
                          bool accept, bool has_lua) {
    StrView view = {0};
    bool present = accept && ops->selection(context, &view);
    Str data = {0};
    if (present && has_lua) str_set(&data, view);
    int selected = state->picker_on_select_ref_;
    int query = state->picker_on_query_change_ref_;
    int key = state->picker_on_key_ref_;
    int change = state->picker_on_select_change_ref_;
    ops->close(context);
    if (has_lua) {
        ops->selected(context, selected, present, str_view(&data));
        ops->unref(context, selected);
        if (query) ops->unref(context, query);
        if (key) ops->unref(context, key);
        if (change) ops->unref(context, change);
    }
    str_free(&data);
}

void editor_picker_input(EditorState *state, Str *query, PickerInput input, bool has_lua,
                         const PickerInputOps *ops, void *context) {
    bool custom_key = has_lua && state->picker_on_key_ref_;
    if (input.tab && !input.escape && !input.enter && custom_key) {
        ops->call_string(context, state->picker_on_key_ref_, input.shift ? SV_LIT("<S-Tab>") : SV_LIT("<Tab>"));
        while (ops->next_char(context) > 0) {}
        return;
    }
    if (input.escape || input.enter) {
        picker_finish(state, ops, context, !input.escape, has_lua);
        return;
    }
    if (input.shortcut && custom_key) {
        ops->call_string(context, state->picker_on_key_ref_, sv_make(&input.shortcut, 1));
        while (ops->next_char(context) > 0) {}
        return;
    }

    // Compare selections by payload, since a filtered result can change at the same index.
    Str before = {0};
    if (state->picker_on_select_change_ref_) {
        StrView data;
        if (ops->selection(context, &data)) str_set(&before, data);
    }
    bool changed = input.backspace && query->len;
    if (changed) {
        str_truncate(query, query->len - 1);
        state->picker_selected_ = 0;
    }
    if (input.next && state->picker_selected_ < INT_MAX &&
        (size_t)(state->picker_selected_ + 1) < ops->result_count(context)) ++state->picker_selected_;
    if (input.previous && state->picker_selected_ > 0) --state->picker_selected_;
    for (int cp = ops->next_char(context); cp > 0; cp = ops->next_char(context)) {
        if (cp >= 32 && cp < 127) {
            str_push(query, (char)cp);
            state->picker_selected_ = 0;
            changed = true;
        }
    }
    if (has_lua && changed && state->picker_on_query_change_ref_)
        ops->call_string(context, state->picker_on_query_change_ref_, str_view(query));
    if (has_lua && state->picker_on_select_change_ref_) {
        StrView data;
        if (ops->selection(context, &data) && !sv_eq(str_view(&before), data))
            ops->call_string(context, state->picker_on_select_change_ref_, data);
    }
    str_free(&before);
}

static void preview_entry_free(PickerPreviewEntry *entry) {
    str_free(&entry->path);
    str_free(&entry->rgba);
    str_free(&entry->info);
}

const PickerPreviewEntry *editor_picker_preview_find(PickerPreviewCache *cache, StrView path, long long mtime) {
    for (size_t i = 0; i < cache->len; ++i) {
        const PickerPreviewEntry *entry = &cache->entries[i];
        if (entry->mtime != mtime || !sv_eq(str_view(&entry->path), path)) continue;
        PickerPreviewEntry recent = *entry;
        size_t last = cache->len - 1;
        if (i < last) {
            memmove(&cache->entries[i], &cache->entries[i + 1], (last - i) * sizeof recent);
            cache->entries[last] = recent;
        }
        return &cache->entries[last];
    }
    return NULL;
}

void editor_picker_preview_add(PickerPreviewCache *cache, StrView path, long long mtime,
                               StrView rgba, int width, int height, StrView info) {
    if (!rgba.len) return;
    PickerPreviewEntry entry = {.mtime = mtime, .width = width, .height = height};
    str_set(&entry.path, path);
    str_set(&entry.rgba, rgba);
    str_set(&entry.info, info);
    if (cache->len == PICKER_PREVIEW_CACHE_SIZE) {
        preview_entry_free(&cache->entries[0]);
        --cache->len;
        memmove(&cache->entries[0], &cache->entries[1], cache->len * sizeof entry);
    }
    cache->entries[cache->len++] = entry;
}

void editor_picker_preview_clear(PickerPreviewCache *cache) {
    for (size_t i = 0; i < cache->len; ++i) preview_entry_free(&cache->entries[i]);
    cache->len = 0;
}

bool editor_picker_preview_due(double requested_at, double now) {
    return now - requested_at >= 0.12;
}

void editor_picker_span_init(PickerHlSpan *span) { *span = (PickerHlSpan){0}; }

void editor_picker_span_free(PickerHlSpan *span) {
    str_free(&span->hl_group);
    editor_picker_span_init(span);
}

void editor_picker_span_copy(PickerHlSpan *span, const PickerHlSpan *source) {
    if (span == source) return;
    span->row = source->row;
    span->col_start = source->col_start;
    span->col_end = source->col_end;
    span->bg = source->bg;
    str_set(&span->hl_group, sv_make(source->hl_group.ptr, source->hl_group.len));
}

void editor_picker_span_move(PickerHlSpan *span, PickerHlSpan *source) {
    if (span == source) return;
    str_free(&span->hl_group);
    *span = *source;
    editor_picker_span_init(source);
}

void editor_picker_span_list_free(PickerHlSpanList *list) {
    for (size_t i = 0; i < list->len; i++) editor_picker_span_free(&list->items[i]);
    array_free(list);
}

void editor_picker_item_records_free(PickerItemRecordList *list) {
    for (size_t i = 0; i < list->len; i++) {
        PickerItemRecord *item = &list->items[i];
        str_free(&item->display);
        str_free(&item->data);
        str_free(&item->key);
        editor_picker_span_list_free(&item->spans);
    }
    array_free(list);
}
