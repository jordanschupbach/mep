#include "editor_decoration.h"
#include "base/mem.h"

#include <string.h>

#define DECORATION_STRINGS(X) \
    X(hl_group) X(virt_text) X(virt_text_hl) X(sign) X(sign_hl) X(sign_shape) X(virt_family)

void editor_decoration_init(Decoration *decoration) {
    *decoration = (Decoration){
        .swatch_color = {.a = 255},
        .bg_color = {.a = 255},
        .fg_color = {.a = 255},
        .virt_scale = 1.0f,
    };
}

void editor_decoration_free(Decoration *decoration) {
#define FREE_FIELD(field) str_free(&decoration->field);
    DECORATION_STRINGS(FREE_FIELD)
#undef FREE_FIELD
}

void editor_decoration_copy(Decoration *decoration, const Decoration *source) {
    if (decoration == source) return;
    Decoration copy = *source;
#define COPY_FIELD(field) copy.field = str_from(str_view(&source->field));
    DECORATION_STRINGS(COPY_FIELD)
#undef COPY_FIELD
    editor_decoration_free(decoration);
    *decoration = copy;
}

void editor_decoration_move(Decoration *decoration, Decoration *source) {
    if (decoration == source) return;
    editor_decoration_free(decoration);
    *decoration = *source;
    editor_decoration_init(source);
}

#undef DECORATION_STRINGS

static uint64_t namespace_key(int id) { return (uint64_t)(int64_t)id; }

DecorationList *editor_decorations_find(const IntMap *namespaces, int id) {
    DecorationList **slot = intmap_get(namespaces, namespace_key(id));
    return slot ? *slot : NULL;
}

static void touch(DecorationList *list) {
    static uint64_t version = 0;
    list->version = ++version;
}

DecorationList *editor_decorations_get(IntMap *namespaces, int id) {
    if (!namespaces->core.value_size) intmap_init(namespaces, sizeof(DecorationList *));
    bool added;
    DecorationList **slot = intmap_put(namespaces, namespace_key(id), &added);
    if (added) *slot = xcalloc(1, sizeof **slot);
    (*slot)->indexed = false;
    touch(*slot);
    return *slot;
}

Decoration editor_decorations_span(const DecorationList *list, int row, const HighlightSpan *span) {
    Decoration decoration;
    editor_decoration_init(&decoration);
    decoration.row = row;
    decoration.col_start = span->col_start;
    decoration.col_end = span->col_end;
    decoration.hl_group = list->groups.items[span->group];
    return decoration;
}

static void touch_spans(DecorationList *list) {
    static uint64_t version = 0;
    list->span_version = ++version;
}

static void free_spans(DecorationList *list) {
    for (size_t row = 0; row < list->span_rows; ++row) free(list->spans[row].items);
    free(list->spans);
    list->spans = NULL;
    list->span_rows = 0;
    strlist_free(&list->groups);
}

static void resize_spans(DecorationList *list, size_t rows) {
    for (size_t row = rows; row < list->span_rows; ++row) free(list->spans[row].items);
    if (rows != list->span_rows) list->spans = xrealloc(list->spans, xmul(rows ? rows : 1, sizeof *list->spans));
    if (rows > list->span_rows)
        memset(list->spans + list->span_rows, 0, (rows - list->span_rows) * sizeof *list->spans);
    list->span_rows = rows;
}

static uint32_t group_index(StrList *groups, StrView name) {
    for (size_t i = 0; i < groups->len; ++i)
        if (sv_eq(str_view(&groups->items[i]), name)) return (uint32_t)i;
    strlist_push(groups, name);
    return (uint32_t)(groups->len - 1);
}

int editor_decorations_set_spans(DecorationList *list, const EditorSyntaxSpan *spans, const uint32_t *row_start,
                                 size_t rows) {
    for (size_t i = 0; i < list->len; ++i) editor_decoration_free(&list->items[i]);
    list->len = 0;
    list->indexed = false;
    resize_spans(list, rows);
    // The caller's names are few and shared, so the address finds most.
    struct {
        const char *name;
        size_t len;
        uint32_t index;
    } seen[64] = {0};
    int changed = 0;
    ARRAY(HighlightSpan) line = ARRAY_INIT;
    for (size_t row = 0; row < rows; ++row) {
        const size_t n = row_start[row + 1] - row_start[row];
        array_resize(&line, n);
        for (size_t i = 0; i < n; ++i) {
            const EditorSyntaxSpan *span = &spans[row_start[row] + i];
            const size_t slot = ((uintptr_t)span->group.ptr >> 4) % 64;
            if (seen[slot].name != span->group.ptr || seen[slot].len != span->group.len) {
                seen[slot].name = span->group.ptr;
                seen[slot].len = span->group.len;
                seen[slot].index = group_index(&list->groups, span->group);
            }
            line.items[i] = (HighlightSpan){span->col_start, span->col_end, seen[slot].index};
        }
        HighlightRow *have = &list->spans[row];
        if (have->len == n && (!n || !memcmp(have->items, line.items, n * sizeof *line.items))) continue;
        if (have->len != n) {
            free(have->items);
            have->items = n ? xmalloc(xmul(n, sizeof *have->items)) : NULL;
            have->len = n;
        }
        if (n) memcpy(have->items, line.items, n * sizeof *line.items);
        ++changed;
    }
    array_free(&line);
    touch_spans(list);
    return changed;
}

// editor_decorations_shift for the spans: the removed rows' go, the rest move,
// and any past the end of the buffer join its last row.
static void shift_spans(DecorationList *list, int at_row, int count, int line_count) {
    if (!list->span_rows) return;
    touch_spans(list);
    const size_t old = list->span_rows, at = at_row < 0 ? 0 : (size_t)at_row;
    if (at < old && count > 0) {
        resize_spans(list, old + (size_t)count);
        memmove(list->spans + at + count, list->spans + at, (old - at) * sizeof *list->spans);
        memset(list->spans + at, 0, (size_t)count * sizeof *list->spans);
    } else if (at < old && count < 0) {
        const size_t gone = (size_t)-count < old - at ? (size_t)-count : old - at;
        for (size_t row = at; row < at + gone; ++row) free(list->spans[row].items);
        memmove(list->spans + at, list->spans + at + gone, (old - at - gone) * sizeof *list->spans);
        memset(list->spans + old - gone, 0, gone * sizeof *list->spans);
        resize_spans(list, old - gone);
    }
    const size_t limit = line_count > 0 ? (size_t)line_count : 1;
    if (list->span_rows <= limit) return;
    HighlightRow *last = &list->spans[limit - 1];
    for (size_t row = limit; row < list->span_rows; ++row) {
        const HighlightRow *from = &list->spans[row];
        if (!from->len) continue;
        last->items = xrealloc(last->items, xmul(last->len + from->len, sizeof *last->items));
        memcpy(last->items + last->len, from->items, from->len * sizeof *last->items);
        last->len += from->len;
    }
    resize_spans(list, limit);
}

static void index_rows(DecorationList *list) {
    free(list->rows);
    list->rows = NULL;
    list->ordered = true;
    for (size_t i = 1; i < list->len && list->ordered; ++i)
        list->ordered = list->items[i - 1].row <= list->items[i].row;
    if (!list->ordered) {
        list->rows = xmalloc(xmul(list->len, sizeof *list->rows));
        for (size_t i = 0; i < list->len; ++i) list->rows[i] = list->items[i].row;
    }
    list->indexed = true;
}

size_t editor_decorations_next_in_rows(DecorationList *list, size_t from, int first_row, int end_row) {
    if (!list->indexed) index_rows(list);
    if (list->ordered) {
        if (from < list->len && list->items[from].row < first_row) {
            size_t lo = from, hi = list->len;
            while (lo < hi) {
                const size_t mid = lo + (hi - lo) / 2;
                if (list->items[mid].row < first_row) lo = mid + 1;
                else hi = mid;
            }
            from = lo;
        }
        return from < list->len && list->items[from].row < end_row ? from : list->len;
    }
    while (from < list->len && (list->rows[from] < first_row || list->rows[from] >= end_row)) ++from;
    return from;
}

DecorationList *editor_decorations_at(const IntMap *namespaces, size_t index) {
    DecorationList **slot = intmap_value_at(namespaces, index);
    return *slot;
}

static void free_rows(DecorationList *rows) {
    for (size_t i = 0; i < rows->len; ++i)
        editor_decoration_free(&rows->items[i]);
    array_free(rows);
    free(rows->rows);
    free_spans(rows);
    free(rows);
}

void editor_decorations_remove(IntMap *namespaces, int id) {
    DecorationList *rows;
    if (intmap_remove(namespaces, namespace_key(id), &rows)) free_rows(rows);
}

void editor_decorations_free(IntMap *namespaces) {
    for (size_t i = 0; i < intmap_len(namespaces); ++i)
        free_rows(editor_decorations_at(namespaces, i));
    intmap_free(namespaces);
}

void editor_decorations_copy(IntMap *target, const IntMap *source) {
    if (target == source) return;
    editor_decorations_free(target);
    for (size_t i = 0; i < intmap_len(source); ++i) {
        const DecorationList *rows = editor_decorations_at(source, i);
        DecorationList *out = editor_decorations_get(target, (int)intmap_key_at(source, i));
        for (size_t j = 0; j < rows->len; ++j) {
            Decoration copy = {0};
            editor_decoration_copy(&copy, &rows->items[j]);
            array_push(out, copy);
        }
        if (!rows->span_version) continue;
        resize_spans(out, rows->span_rows);
        for (size_t row = 0; row < rows->span_rows; ++row) {
            const HighlightRow *from = &rows->spans[row];
            if (!from->len) continue;
            out->spans[row].items = xmalloc(xmul(from->len, sizeof *from->items));
            memcpy(out->spans[row].items, from->items, from->len * sizeof *from->items);
            out->spans[row].len = from->len;
        }
        for (size_t k = 0; k < rows->groups.len; ++k) strlist_push(&out->groups, str_view(&rows->groups.items[k]));
        touch_spans(out);
    }
}

void editor_decorations_shift(IntMap *namespaces, int at_row, int count, int line_count) {
    const int removed = count < 0 ? -count : 0;
    for (size_t i = 0; i < intmap_len(namespaces); ++i) {
        DecorationList *rows = editor_decorations_at(namespaces, i);
        rows->indexed = false;
        touch(rows);
        shift_spans(rows, at_row, count, line_count);
        size_t keep = 0;
        for (size_t j = 0; j < rows->len; ++j) {
            Decoration *decoration = &rows->items[j];
            if (decoration->row >= at_row && decoration->row < at_row + removed) {
                editor_decoration_free(decoration);
                continue;
            }
            int row = decoration->row;
            if (row >= at_row + removed) row += count;
            if (row >= line_count) row = line_count - 1;
            decoration->row = row < 0 ? 0 : row;
            if (keep != j) rows->items[keep] = *decoration;
            ++keep;
        }
        rows->len = keep;
    }
}
