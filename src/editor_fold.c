#include "editor_fold.h"

#include "editor_state.h"
#include "treesitter_extract.h"

#include <limits.h>

static bool covers(const FoldSpan *fold, int row) {
    return fold->start_row <= row && row <= fold->end_row;
}

static int64_t width(const FoldSpan *fold) {
    return (int64_t)fold->end_row - fold->start_row;
}

static int clamp_row(int64_t row, size_t count) {
    if (row <= 0 || !count) return 0;
    size_t last = count - 1;
    if (last > INT_MAX) last = INT_MAX;
    return (uint64_t)row > last ? (int)last : (int)row;
}

void editor_fold_normalize(BufferCore *buffer) {
    buffer->folds_normalized_line_count = (int)buffer->lines.len;
    folds_normalize(&buffer->folds, (int)buffer->lines.len);
}

void editor_fold_normalize_if_stale(BufferCore *buffer) {
    if (buffer->folds_normalized_line_count != (int)buffer->lines.len)
        editor_fold_normalize(buffer);
}

bool editor_fold_closed_at(const BufferCore *buffer, int row) {
    for (size_t i = 0; i < buffer->folds.len; ++i) {
        const FoldSpan *fold = &buffer->folds.items[i];
        if (fold->closed && covers(fold, row)) return true;
    }
    return false;
}

void editor_fold_toggle_at(BufferCore *buffer, int row) {
    editor_fold_normalize_if_stale(buffer);
    bool close = !editor_fold_closed_at(buffer, row);
    if (close) editor_fold_enable(buffer, true);
    editor_fold_set_at(buffer, row, close, false);
}

void editor_fold_toggle_start(BufferCore *buffer, int row) {
    FoldSpan *widest = NULL;
    for (size_t i = 0; i < buffer->folds.len; ++i) {
        FoldSpan *fold = &buffer->folds.items[i];
        if (fold->start_row == row && (!widest || fold->end_row > widest->end_row)) widest = fold;
    }
    if (widest) widest->closed = !widest->closed;
}

void editor_fold_set_at(BufferCore *buffer, int row, bool closed, bool recursive) {
    FoldSpan *selected = NULL;
    for (size_t i = 0; i < buffer->folds.len; ++i) {
        FoldSpan *fold = &buffer->folds.items[i];
        if (!covers(fold, row) || (!recursive && closed == fold->closed)) continue;
        if (!selected || (!recursive && closed ? width(fold) <= width(selected) : width(fold) > width(selected)))
            selected = fold;
    }
    if (!selected) return;
    if (!recursive) {
        selected->closed = closed;
        return;
    }
    for (size_t i = 0; i < buffer->folds.len; ++i) {
        FoldSpan *fold = &buffer->folds.items[i];
        if (fold->start_row >= selected->start_row && fold->end_row <= selected->end_row) fold->closed = closed;
    }
}

bool editor_fold_delete_at(BufferCore *buffer, int row, bool recursive) {
    FoldList *list = &buffer->folds;
    const FoldSpan *selected = NULL;
    for (size_t i = 0; i < list->len; ++i) {
        const FoldSpan *fold = &list->items[i];
        if (covers(fold, row) && (!selected || width(fold) <= width(selected))) selected = fold;
    }
    if (!selected) return false;
    const int start = selected->start_row, end = selected->end_row;
    Str provider = str_from(str_view(&selected->provider));
    size_t kept = 0;
    for (size_t i = 0; i < list->len; ++i) {
        FoldSpan *fold = &list->items[i];
        const bool remove = recursive ? covers(fold, row) :
            fold->start_row == start && fold->end_row == end && sv_eq(str_view(&fold->provider), str_view(&provider));
        if (remove) str_free(&fold->provider);
        else list->items[kept++] = *fold;
    }
    list->len = kept;
    str_free(&provider);
    if (!kept) buffer->fold_level = -1;
    return true;
}

void editor_fold_delete_all(BufferCore *buffer) {
    folds_list_free(&buffer->folds);
    buffer->folds_closed_before_disable.len = 0;
    buffer->fold_level = -1;
    buffer->fold_providers_suppressed = true;
}

void editor_fold_reveal(BufferCore *buffer, int row) {
    for (size_t i = 0; i < buffer->folds.len; ++i) {
        FoldSpan *fold = &buffer->folds.items[i];
        if (fold->start_row < row && row <= fold->end_row) fold->closed = false;
    }
}

int editor_fold_next_start(const BufferCore *buffer, int row) {
    int best = -1;
    for (size_t i = 0; i < buffer->folds.len; ++i) {
        const int start = buffer->folds.items[i].start_row;
        if (start > row && (best < 0 || start < best)) best = start;
    }
    return best;
}

int editor_fold_prev_end(const BufferCore *buffer, int row) {
    int best = -1;
    for (size_t i = 0; i < buffer->folds.len; ++i) {
        const int end = buffer->folds.items[i].end_row;
        if (end < row && end > best) best = end;
    }
    return best;
}

void editor_fold_enable(BufferCore *buffer, bool enabled) {
    if (enabled == buffer->fold_enabled) return;
    BufferFoldRows *rows = &buffer->folds_closed_before_disable;
    if (!enabled) rows->len = 0;
    for (size_t i = 0; i < buffer->folds.len; ++i) {
        FoldSpan *fold = &buffer->folds.items[i];
        if (!enabled) {
            if (fold->closed) array_push(rows, fold->start_row);
            fold->closed = false;
        } else {
            for (size_t j = 0; j < rows->len; ++j) {
                if (rows->items[j] == fold->start_row) {
                    fold->closed = true;
                    break;
                }
            }
        }
    }
    if (enabled) rows->len = 0;
    buffer->fold_enabled = enabled;
}

int editor_fold_open_row(const BufferCore *buffer, int row, bool below) {
    int target = row;
    for (size_t i = 0; i < buffer->folds.len; ++i) {
        const FoldSpan *fold = &buffer->folds.items[i];
        if (!fold->closed || !covers(fold, row)) continue;
        if (below && fold->end_row > target) target = fold->end_row;
        if (!below && fold->start_row < target) target = fold->start_row;
    }
    return target;
}

static void snap_split(const BufferCore *buffer, SplitNode *node, int id) {
    if (!node) return;
    if (node->dir == SPLIT_LEAF) {
        if (node->pane.buffer_id != id) return;
        CursorPos *cursor = &node->pane.cursor;
        int fold_start;
        if (!folds_row_hidden(buffer->folds.items, buffer->folds.len, cursor->row, &fold_start)) return;
        cursor->row = clamp_row(fold_start, buffer->lines.len);
        size_t len = buffer->lines.len ? buffer->lines.items[cursor->row].len : 0;
        if (cursor->col < 0) cursor->col = 0;
        if ((size_t)cursor->col > len) cursor->col = (int)len;
        return;
    }
    for (size_t i = 0; i < node->children.len; ++i) snap_split(buffer, node->children.items[i], id);
}

void editor_fold_snap_panes(EditorState *editor, const BufferCore *buffer, int id) {
    if (!buffer->folds.len) return;
    for (size_t i = 0; i < editor->projects_.len; ++i) {
        Project *project = &editor->projects_.items[i];
        for (size_t j = 0; j < project->workspaces.len; ++j) {
            Workspace *workspace = &project->workspaces.items[j];
            for (size_t k = 0; k < workspace->tabs.len; ++k) snap_split(buffer, workspace->tabs.items[k].root, id);
        }
    }
}

int editor_fold_visible_step(const BufferCore *buffer, int row, int direction) {
    int64_t next = (int64_t)row - 1;
    if (direction > 0) {
        int end = row;
        for (size_t i = 0; i < buffer->folds.len; ++i) {
            const FoldSpan *fold = &buffer->folds.items[i];
            if (fold->closed && fold->start_row == row && fold->end_row > end) end = fold->end_row;
        }
        next = (int64_t)end + 1;
    } else if (next >= 0) {
        int start;
        if (folds_row_hidden(buffer->folds.items, buffer->folds.len, (int)next, &start)) next = start;
    }
    return clamp_row(next, buffer->lines.len);
}

static int fold_depth(const FoldList *folds, const FoldSpan *target) {
    int depth = 1;
    for (size_t i = 0; i < folds->len; ++i) {
        const FoldSpan *fold = &folds->items[i];
        if (fold->start_row <= target->start_row && fold->end_row >= target->end_row &&
            (fold->start_row != target->start_row || fold->end_row != target->end_row)) ++depth;
    }
    return depth;
}

static int max_depth(const FoldList *folds) {
    int deepest = 0;
    for (size_t i = 0; i < folds->len; ++i) {
        int depth = fold_depth(folds, &folds->items[i]);
        if (depth > deepest) deepest = depth;
    }
    return deepest;
}

void editor_fold_set_all(BufferCore *buffer, bool closed) {
    for (size_t i = 0; i < buffer->folds.len; ++i) buffer->folds.items[i].closed = closed;
    buffer->fold_level = closed ? 0 : max_depth(&buffer->folds);
}

void editor_fold_adjust_level(BufferCore *buffer, int delta) {
    int deepest = max_depth(&buffer->folds);
    int64_t level = (int64_t)(buffer->fold_level < 0 ? deepest : buffer->fold_level) + delta;
    buffer->fold_level = level < 0 ? 0 : level > deepest ? deepest : (int)level;
    for (size_t i = 0; i < buffer->folds.len; ++i)
        buffer->folds.items[i].closed = fold_depth(&buffer->folds, &buffer->folds.items[i]) > buffer->fold_level;
}

void editor_fold_create(BufferCore *buffer, int start, int end, bool closed, StrView provider) {
    if (start > end) {
        int swap = start;
        start = end;
        end = swap;
    }
    if (start < 0) start = 0;
    if (end >= (int)buffer->lines.len) end = (int)buffer->lines.len - 1;
    if (start >= end) return;
    for (size_t i = 0; i < buffer->folds.len; ++i) {
        FoldSpan *fold = &buffer->folds.items[i];
        if (fold->start_row != start || fold->end_row != end) continue;
        fold->closed = fold->closed || closed;
        if (sv_eq_cstr(provider, "manual")) str_set(&fold->provider, provider);
        return;
    }
    if (!closed && buffer->fold_enabled) {
        const IntMap *rows = strmap_get(&buffer->fold_closed_rows_by_provider, provider);
        closed = rows && intmap_has(rows, (uint64_t)start);
    }
    folds_list_push(&buffer->folds, start, end, closed, provider);
    buffer->folds_normalized_line_count = -1;
}

void editor_fold_clear_provider(BufferCore *buffer, StrView provider) {
    StrMap *providers = &buffer->fold_closed_rows_by_provider;
    if (!providers->core.value_size) strmap_init(providers, sizeof(IntMap));
    bool added = false;
    IntMap *rows = strmap_put(providers, provider, &added);
    if (added) intmap_init(rows, sizeof(bool));
    else intmap_clear(rows);

    FoldList *folds = &buffer->folds;
    size_t kept = 0;
    for (size_t i = 0; i < folds->len; ++i) {
        FoldSpan *fold = &folds->items[i];
        if (sv_eq(str_view(&fold->provider), provider)) {
            if (fold->closed) *(bool *)intmap_put(rows, (uint64_t)fold->start_row, NULL) = true;
            str_free(&fold->provider);
        } else {
            folds->items[kept++] = *fold;
        }
    }
    folds->len = kept;
}

static IntMap first_provider_state(const BufferCore *buffer, StrView provider) {
    IntMap rows;
    intmap_init(&rows, sizeof(bool));
    for (size_t i = 0; i < buffer->folds.len; ++i) {
        const FoldSpan *fold = &buffer->folds.items[i];
        if (!sv_eq(str_view(&fold->provider), provider)) continue;
        bool added;
        bool *closed = intmap_put(&rows, (uint64_t)fold->start_row, &added);
        if (added) *closed = fold->closed;
    }
    return rows;
}

static bool previously_closed(const IntMap *rows, int start) {
    const bool *closed = intmap_get(rows, (uint64_t)start);
    return closed && *closed;
}

void editor_fold_recompute_org(BufferCore *buffer) {
    StrView provider = SV_LIT("org");
    IntMap before = first_provider_state(buffer, provider);
    editor_fold_clear_provider(buffer, provider);
    Str text = strlist_join(&buffer->lines, SV_LIT("\n"));
    MepTsFoldRanges ranges = mep_ts_fold_ranges_collect(provider, str_view(&text));
    for (size_t i = 0; i < ranges.len; ++i) {
        int start = ranges.items[i].start_row;
        folds_list_push(&buffer->folds, start, ranges.items[i].end_row, previously_closed(&before, start), provider);
    }
    mep_ts_fold_ranges_free(&ranges);
    str_free(&text);
    intmap_free(&before);
}

void editor_fold_recompute_marker(BufferCore *buffer) {
    StrView provider = SV_LIT("marker");
    IntMap before = first_provider_state(buffer, provider);
    editor_fold_clear_provider(buffer, provider);
    ARRAY(int) stack = {0};
    for (size_t i = 0; i < buffer->lines.len; ++i) {
        StrView line = str_view(&buffer->lines.items[i]);
        size_t pos = 0;
        while (pos < line.len) {
            size_t open = sv_find(line, SV_LIT("{{{"), pos);
            size_t close = sv_find(line, SV_LIT("}}}"), pos);
            if (open == SV_NPOS && close == SV_NPOS) break;
            if (open < close) {
                array_push(&stack, (int)i);
                pos = open + 3;
            } else {
                if (stack.len) {
                    int start = stack.items[--stack.len];
                    editor_fold_create(buffer, start, (int)i, previously_closed(&before, start), provider);
                }
                pos = close + 3;
            }
        }
    }
    array_free(&stack);
    intmap_free(&before);
}
