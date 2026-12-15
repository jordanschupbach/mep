#include "editor.h"
#include "editor_fold.h"
#include "base/mem.h"

void ed_toggle_fold_at_row(EditorState *e, int row) {
    editor_fold_toggle_at(ed_buf(e), row);
}

void ed_create_fold(EditorState *e, int start_row, int end_row, bool closed, StrView provider) {
    editor_fold_create(ed_buf(e), start_row, end_row, closed, provider);
}

void ed_normalize_folds(BufferCore *buf) {
    editor_fold_normalize(buf);
}

void ed_normalize_folds_if_stale(BufferCore *buf) {
    editor_fold_normalize_if_stale(buf);
}

void ed_clear_folds_from_provider(EditorState *e, StrView provider) {
    editor_fold_clear_provider(ed_buf(e), provider);
}

void ed_open_folds_at_row(EditorState *e, int row, bool recursive) {
    editor_fold_set_at(ed_buf(e), row, false, recursive);
}

void ed_delete_all_folds(EditorState *e) {
    editor_fold_delete_all(ed_buf(e));
}

void ed_open_folds_to_reveal_row(EditorState *e, int row) {
    editor_fold_reveal(ed_buf(e), row);
}

int ed_next_fold_start_row(EditorState *e, int row) {
    return editor_fold_next_start(ed_buf(e), row);
}

int ed_prev_fold_end_row(EditorState *e, int row) {
    return editor_fold_prev_end(ed_buf(e), row);
}

void ed_set_folds_enabled(EditorState *e, bool enabled) {
    editor_fold_enable(ed_buf(e), enabled);
}

int ed_fold_aware_open_row(EditorState *e, int row, bool below) {
    return editor_fold_open_row(ed_buf(e), row, below);
}

int ed_step_visible_row(EditorState *e, int row, int dir) {
    return editor_fold_visible_step(ed_buf(e), row, dir);
}

void ed_recompute_org_folds(EditorState *e) {
    editor_fold_recompute_org(ed_buf(e));
}

void ed_recompute_marker_folds(EditorState *e) {
    editor_fold_recompute_marker(ed_buf(e));
}

void ed_set_all_folds_closed(EditorState *e, bool closed) {
    editor_fold_set_all(ed_buf(e), closed);
}

void ed_adjust_fold_level(EditorState *e, int delta) {
    editor_fold_adjust_level(ed_buf(e), delta);
}

void ed_toggle_fold_at_cursor(EditorState *e) {
    ed_toggle_fold_at_row(e, ed_cur_pane(e)->cursor.row);
}

void ed_toggle_fold_starting_at(EditorState *e, int row) {
    if (ed_is_org_buffer(e)) ed_recompute_org_folds(e);
    if (ed_is_mepml_buffer(e)) ed_recompute_mepml_folds(e);
    ed_normalize_folds_if_stale(ed_buf(e));
    editor_fold_toggle_start(ed_buf(e), row);
}

void ed_close_folds_at_row(EditorState *e, int row, bool recursive) {
    ed_set_folds_enabled(e, true);
    editor_fold_set_at(ed_buf(e), row, true, recursive);
}

void ed_toggle_folds_at_row_recursive(EditorState *e, int row) {
    ed_set_folds_enabled(e, true);
    editor_fold_set_at(ed_buf(e), row, !editor_fold_closed_at(ed_buf(e), row), true);
}

void ed_delete_fold_at_row(EditorState *e, int row, bool recursive) {
    if (!editor_fold_delete_at(ed_buf(e), row, recursive)) ed_set_status_message(e, SV_LIT("No fold at the cursor"));
}

void ed_recompute_lazy_fold_providers(EditorState *e) {
    if (ed_buf(e)->fold_providers_suppressed) return;
    if (ed_is_org_buffer(e)) ed_recompute_org_folds(e);
    if (ed_is_mepml_buffer(e)) ed_recompute_mepml_folds(e);
    ed_recompute_marker_folds(e);
    BufferCore *buf = ed_buf(e);
    if (!buf->fold_enabled) {
        for (size_t i = 0; i < buf->folds.len; i++) buf->folds.items[i].closed = false;
    }
    ed_normalize_folds_if_stale(buf);
}

void ed_update_folds(EditorState *e) {
    ed_buf(e)->fold_providers_suppressed = false;
    ed_recompute_lazy_fold_providers(e);
    ed_open_folds_to_reveal_row(e, ed_cur_pane(e)->cursor.row);
}

void ed_snap_cursor_out_of_closed_fold(EditorState *e) {
    int row = 0;
    if (!ed_is_row_hidden_by_fold(e, ed_cur_pane(e)->cursor.row, &row)) return;
    int last = (int)ed_buf(e)->lines.len - 1;
    if (row > last) row = last;
    ed_cur_pane(e)->cursor = ed_first_non_blank(e, row < 0 ? 0 : row);
    ed_clamp_cursor(e);
}

bool ed_is_row_hidden_by_fold(EditorState *e, int row, int *fold_start_row) {
    const FoldList *folds = &ed_buf(e)->folds;
    return folds_row_hidden(folds->items, folds->len, row, fold_start_row);
}

void ed_snap_pane_cursors_out_of_closed_folds(EditorState *e, int id) {
    if (id < 0 || (size_t)id >= e->buffers_.len) return;
    editor_fold_snap_panes(e, ed_buffer_at(e, (size_t)id), id);
}

bool ed_is_org_buffer(EditorState *e) {
    return sv_ends_with(str_view(&ed_buf(e)->filename), SV_LIT(".org"));
}

void ed_shift_folds_for_line_edit(EditorState *e, int at_row, int count) {
    ed_shift_folds_for_line_edit_2(e, ed_buf(e), at_row, count);
}

void ed_shift_folds_for_line_edit_2(EditorState *e, BufferCore *buf, int at_row, int count) {
    (void)e;
    folds_shift(&buf->folds, at_row, count, (int)buf->lines.len);
    buf->folds_normalized_line_count = (int)buf->lines.len;
}

static StrView *line_views(const StrList *lines) {
    StrView *views = xmalloc(xmul(lines->len, sizeof *views));
    for (size_t i = 0; i < lines->len; ++i) views[i] = str_view(&lines->items[i]);
    return views;
}

void ed_shift_folds_for_replace(EditorState *e, BufferCore *buf, const EdFoldAnchorList *anchors, int at_row,
                                 int removed, int inserted) {
    (void)e;
    StrView *views = line_views(&buf->lines);
    folds_shift_for_replace(&buf->folds, anchors->items, anchors->len, at_row, removed, inserted, views, buf->lines.len);
    free(views);
    buf->folds_normalized_line_count = (int)buf->lines.len;
}

void ed_shift_folds_for_text_swap(EditorState *e, BufferCore *buf, const StrList *before) {
    (void)e;
    StrView *old = line_views(before), *now = line_views(&buf->lines);
    folds_shift_for_text_swap(&buf->folds, old, before->len, now, buf->lines.len);
    free(old);
    free(now);
    buf->folds_normalized_line_count = (int)buf->lines.len;
}
