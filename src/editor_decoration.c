#include "editor_decoration.h"
#include "base/mem.h"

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

DecorationList *editor_decorations_get(IntMap *namespaces, int id) {
    if (!namespaces->core.value_size) intmap_init(namespaces, sizeof(DecorationList *));
    bool added;
    DecorationList **slot = intmap_put(namespaces, namespace_key(id), &added);
    if (added) *slot = xcalloc(1, sizeof **slot);
    (*slot)->indexed = false;
    return *slot;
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
    }
}

void editor_decorations_shift(IntMap *namespaces, int at_row, int count, int line_count) {
    const int removed = count < 0 ? -count : 0;
    for (size_t i = 0; i < intmap_len(namespaces); ++i) {
        DecorationList *rows = editor_decorations_at(namespaces, i);
        rows->indexed = false;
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
