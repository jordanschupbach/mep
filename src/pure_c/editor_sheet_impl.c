#include "editor.h"
#include "editor_sheet.h"
#include "editor_internal.h"
#include "editor_register.h"
#include "lua_env.h"
#include "lua_bind_sheet.h"

bool ed_is_sheet_buffer(EditorState *e, int buffer_id) {
    return editor_sheet_find(e, buffer_id) != NULL;
}

const SheetSession *ed_get_sheet(EditorState *e, int buffer_id) {
    return editor_sheet_find(e, buffer_id);
}

SheetSession *ed_get_sheet_mutable(EditorState *e, int buffer_id) {
    return editor_sheet_find(e, buffer_id);
}

SheetView *ed_sheet_view_mutable(EditorState *e, int buffer_id) {
    return editor_sheet_active_view(ed_get_sheet_mutable(e, buffer_id));
}

const SheetView *ed_sheet_view_for(EditorState *e, int buffer_id) {
    return editor_sheet_ordered_view(ed_get_sheet_mutable(e, buffer_id));
}

void ed_set_sheet_font_metrics(EditorState *e, int buffer_id, float line_height, float char_width) {
    editor_sheet_font_metrics(ed_get_sheet_mutable(e, buffer_id), line_height, char_width);
}

void ed_sheet_sort_clear(EditorState *e, int buffer_id) {
    editor_sheet_clear_sort(ed_get_sheet_mutable(e, buffer_id), &e->status_message_);
}

void ed_sheet_add_filter(EditorState *e, int buffer_id, const SheetFilter *filter) {
    editor_sheet_filter(ed_get_sheet_mutable(e, buffer_id), filter, &e->status_message_);
}

void ed_sheet_clear_filters(EditorState *e, int buffer_id, int col) {
    editor_sheet_clear_filters(ed_get_sheet_mutable(e, buffer_id), col, &e->status_message_);
}

void ed_sheet_freeze(EditorState *e, int buffer_id, int rows, int cols) {
    editor_sheet_freeze(ed_get_sheet_mutable(e, buffer_id), rows, cols, &e->status_message_);
}

void ed_sheet_toggle_wrap(EditorState *e, int buffer_id) {
    editor_sheet_toggle_wrap(ed_get_sheet_mutable(e, buffer_id), &e->status_message_);
}

void ed_sheet_set_edit_caret(EditorState *e, int buffer_id, int byte_offset) {
    editor_sheet_set_caret(ed_get_sheet_mutable(e, buffer_id), byte_offset);
}

void ed_sheet_report_stats(EditorState *e, int buffer_id, int col) {
    editor_sheet_report_stats(ed_get_sheet_mutable(e, buffer_id), col, e->mode_ == EDITOR_MODE_SHEET_VISUAL, &e->status_message_);
}

bool ed_sheet_find(EditorState *e, int buffer_id, StrView query, bool forward) {
    return editor_sheet_find_cell(ed_get_sheet_mutable(e, buffer_id), query, e->ignore_case_, forward, &e->status_message_);
}

bool ed_sheet_apply_view_order(EditorState *e, int buffer_id, bool force) {
    return editor_sheet_apply_order(ed_get_sheet_mutable(e, buffer_id), force, kMaxUndo, &e->status_message_);
}

void ed_sheet_zoom_by(EditorState *e, int buffer_id, float factor) {
    editor_sheet_zoom(ed_get_sheet_mutable(e, buffer_id), factor, false, &e->status_message_);
}

void ed_sheet_zoom_reset(EditorState *e, int buffer_id) {
    editor_sheet_zoom(ed_get_sheet_mutable(e, buffer_id), 1.0f, true, &e->status_message_);
}

void ed_resize_sheet_viewport(EditorState *e, int buffer_id, int w, int h) {
    editor_sheet_resize(ed_get_sheet_mutable(e, buffer_id), w, h);
}

void ed_next_sheet(EditorState *e) {
    editor_sheet_switch(ed_get_sheet_mutable(e, ed_cur_pane(e)->buffer_id), true, &e->status_message_);
}

void ed_prev_sheet(EditorState *e) {
    editor_sheet_switch(ed_get_sheet_mutable(e, ed_cur_pane(e)->buffer_id), false, &e->status_message_);
}

void ed_ensure_sheet_views(EditorState *e, SheetSession *sess) {
    (void)e;
    editor_sheet_ensure_views(sess);
}

void ed_reclamp_sheet_cursor(EditorState *e, SheetSession *sess) {
    (void)e;
    editor_sheet_reclamp_cursor(sess);
}

void ed_move_sheet_cursor_rows(EditorState *e, SheetSession *sess, SheetView *view, int delta) {
    (void)e;
    editor_sheet_move_rows(sess, view, delta);
}

void ed_sheet_step_col_width(EditorState *e, int buffer_id, int delta, bool all_cols) {
    editor_sheet_step_col_width(ed_get_sheet_mutable(e, buffer_id), delta, all_cols, e->mode_ == EDITOR_MODE_SHEET_VISUAL, &e->status_message_);
}

void ed_sheet_step_row_height(EditorState *e, int buffer_id, int delta, bool all_rows) {
    editor_sheet_step_row_height(ed_get_sheet_mutable(e, buffer_id), delta, all_rows, e->mode_ == EDITOR_MODE_SHEET_VISUAL, &e->status_message_);
}

void ed_wheel_scroll_sheet(EditorState *e, float dx, float dy) {
    editor_sheet_wheel(ed_get_sheet_mutable(e, ed_cur_pane(e)->buffer_id), dx, dy, &e->wheel_accum_sheet_row_, &e->wheel_accum_sheet_col_,
                       ED_INTERNAL_WHEEL_LINES_PER_NOTCH, ED_INTERNAL_WHEEL_COLS_PER_NOTCH, &e->status_message_);
}

void ed_sheet_yank(EditorState *e, int id, char what) {
    Str output = {0};
    bool linewise = false;
    if (!editor_sheet_yank(ed_get_sheet_mutable(e, id), what, &output, &linewise, &e->status_message_)) {
        str_free(&output);
        return;
    }
    Register *target = ed_register_for(e, 0);
    str_free(&target->text);
    target->text = output;
    target->linewise = linewise;
    target->blockwise = false;
    editor_register_copy(ed_register_for(e, '0'), target);
    ed_sync_unnamed_to_system_clipboard(e);
}

void ed_sheet_paste(EditorState *e, int id) {
    SheetSession *session = ed_get_sheet_mutable(e, id);
    if (!session || !session->wb.sheets.len) return;
    ed_pull_system_clipboard(e);
    const Register *reg = ed_register_for(e, 0);
    editor_sheet_paste(session, str_view(&reg->text), reg->linewise, kMaxUndo, &e->status_message_);
}

bool ed_sheet_resize_step(EditorState *e, StrView direction) {
    int id = ed_cur_pane(e)->buffer_id;
    if (!ed_is_sheet_buffer(e, id)) return false;
    if (e->mode_ != EDITOR_MODE_SHEET_NORMAL && e->mode_ != EDITOR_MODE_SHEET_VISUAL &&
        e->mode_ != EDITOR_MODE_SHEET_INSERT) return false;
    if (sv_eq(direction, SV_LIT("left"))) ed_sheet_step_col_width(e, id, -kSheetColWidthStep, false);
    else if (sv_eq(direction, SV_LIT("right"))) ed_sheet_step_col_width(e, id, kSheetColWidthStep, false);
    else if (sv_eq(direction, SV_LIT("up"))) ed_sheet_step_row_height(e, id, -kSheetRowHeightStep, false);
    else if (sv_eq(direction, SV_LIT("down"))) ed_sheet_step_row_height(e, id, kSheetRowHeightStep, false);
    else return false;
    return true;
}

void ed_sheet_sort_column(EditorState *e, int id, int col, SheetSortMode kind, bool descending) {
    editor_sheet_sort(ed_get_sheet_mutable(e, id), col, (SheetSort){col, kind, descending}, &e->status_message_);
}

void ed_sheet_set_column_width(EditorState *e, int id, int col, int px) {
    SheetView *view = ed_sheet_view_mutable(e, id);
    if (view && col >= 0) sheet_set_col_width(view, col, px);
}

void ed_sheet_set_row_height_px(EditorState *e, int id, int row, int px) {
    SheetView *view = ed_sheet_view_mutable(e, id);
    if (view && row >= 0) sheet_set_row_height(view, row, px);
}

void ed_sheet_request_autofit(EditorState *e, int id, int col) {
    SheetSession *session = ed_get_sheet_mutable(e, id);
    if (!session) return;
    session->autofit_request = col;
    session->autofit_pending = true;
}

void ed_sheet_request_row_fit(EditorState *e, int id, int row) {
    SheetSession *session = ed_get_sheet_mutable(e, id);
    if (!session) return;
    session->rowfit_request = row;
    session->rowfit_pending = true;
}

bool ed_sheet_show_as_text(EditorState *e, int id) {
    SheetSession *sess = ed_get_sheet_mutable(e, id);
    if (!sess || !sv_eq(str_view(&sess->wb.source_format), SV_LIT("csv"))) {
        ed_set_status_message(e, SV_LIT("E: only a .csv grid can be shown as text"));
        return false;
    }
    if (sess->editing) {
        ed_set_status_message(e, SV_LIT("E: finish editing the cell first"));
        return false;
    }
    Str text = {0};
    if (sess->modified) {
        Str error = {0};
        if (!sheet_save_csv(&sess->wb, &text, &error)) {
            str_set(&e->status_message_, SV_LIT("E: "));
            str_append(&e->status_message_, str_view(&error));
            str_free(&error);
            str_free(&text);
            return false;
        }
        str_free(&error);
    } else {
        str_append_n(&text, (const char *)sess->original_bytes.items, sess->original_bytes.len);
    }
    int row = sess->cursor_row;
    BufferCore *buf = ed_buffer_at(e, (size_t)id);
    bool modified = sess->modified || buf->modified;
    editor_sheet_stash_view(e, sess);
    editor_sheet_remove(e, id);
    editor_buffer_lines_load_file_text(&buf->lines, str_view(&text));
    str_free(&text);
    buf->modified = modified;
    editor_buffer_undo_reset(buf, true);
    Pane *pane = ed_cur_pane(e);
    if (pane->buffer_id == id) {
        if (row >= (int)buf->lines.len) row = (int)buf->lines.len - 1;
        pane->cursor = (CursorPos){row, 0};
        pane->scroll_row = row > 5 ? row - 5 : 0;
    }
    e->pending_g_ = false;
    ed_sync_mode_to_active_pane_buffer(e);
    if (e->lua_ && ed_cur_pane(e)->buffer_id == id)
        lua_env_do_string(e->lua_, "if mep.syntax_highlight then mep.syntax_highlight() end");
    ed_set_status_message(e, SV_LIT("plain text -- :MepSheetGrid (or <leader>Sv) shows the grid again"));
    return true;
}

bool ed_sheet_show_as_grid(EditorState *e, int id) {
    if (id < 0 || (size_t)id >= e->buffers_.len) return false;
    BufferCore *buf = ed_buffer_at(e, (size_t)id);
    if (ed_is_sheet_buffer(e, id)) return true;
    if (!sheet_is_csv_path(str_view(&buf->filename))) {
        ed_set_status_message(e, SV_LIT("E: only a .csv buffer can be shown as a grid"));
        return false;
    }
    Str text = {0}, error = {0};
    for (size_t i = 0; i < buf->lines.len; i++) {
        str_append(&text, str_view(&buf->lines.items[i]));
        str_push(&text, '\n');
    }
    Workbook wb;
    sheet_workbook_init(&wb);
    if (!sheet_load_csv((const unsigned char *)text.ptr, text.len, &wb, &error)) {
        str_set(&e->status_message_, SV_LIT("E: "));
        str_append(&e->status_message_, str_view(&error));
        str_free(&error);
        str_free(&text);
        sheet_workbook_free(&wb);
        return false;
    }
    str_free(&error);
    SheetSession *sess = editor_sheet_create(e, id, &wb, (const unsigned char *)text.ptr, text.len);
    str_free(&text);
    sess->modified = buf->modified;
    Pane *pane = ed_cur_pane(e);
    int row = pane->buffer_id == id ? pane->cursor.row : 0;
    int last = sess->wb.sheets.len ? sess->wb.sheets.items[0].max_row : 0;
    if (row > last) row = last;
    sess->cursor_row = row < 0 ? 0 : row;
    editor_sheet_restore_view(e, sess);
    strlist_free(&buf->lines);
    strlist_push(&buf->lines, SV_LIT(""));
    editor_buffer_undo_reset(buf, true);
    if (pane->buffer_id == id) {
        pane->cursor = (CursorPos){0};
        pane->scroll_row = 0;
        ed_reclamp_sheet_cursor(e, sess);
    }
    e->pending_g_ = false;
    ed_sync_mode_to_active_pane_buffer(e);
    str_clear(&e->status_message_);
    return true;
}

void ed_sheet_toggle_text(EditorState *e, int id) {
    if (ed_is_sheet_buffer(e, id)) ed_sheet_show_as_text(e, id);
    else ed_sheet_show_as_grid(e, id);
}

void ed_sheet_set_cursor_from_mouse(EditorState *e, int id, int row, int col, bool extend) {
    EditorSheetInputResult result = editor_sheet_mouse_cursor(ed_get_sheet_mutable(e, id), row, col, extend,
                                                              e->mode_ == EDITOR_MODE_SHEET_VISUAL);
    if (result == EDITOR_SHEET_NORMAL) e->mode_ = EDITOR_MODE_SHEET_NORMAL;
    if (result == EDITOR_SHEET_VISUAL) e->mode_ = EDITOR_MODE_SHEET_VISUAL;
}

SheetValue ed_evaluate_sheet_cell(EditorState *e, int id, int row, int col) {
    SheetSession *sess = ed_get_sheet_mutable(e, id);
    SheetValue value;
    sheet_value_init(&value);
    if (sess) sheet_evaluate_cell(&sess->wb, sess->active_sheet, row, col, &value);
    return value;
}

void ed_open_sheet_in_place(EditorState *e, StrView path, const unsigned char *bytes, size_t len) {
    int id = -1;
    for (size_t i = 0; i < e->buffers_.len; i++) {
        if (!ed_buffer_in_active_workspace(e, (int)i)) continue;
        BufferCore *buf = ed_buffer_at(e, i);
        if (!buf->deleted && buf->filename.len && sv_eq(str_view(&buf->filename), path)) {
            id = (int)i;
            break;
        }
    }
    if (id < 0) {
        Workbook wb;
        sheet_workbook_init(&wb);
        Str error = {0};
        if (!editor_sheet_load(path, bytes, len, &wb, &error)) {
            str_set(&e->status_message_, SV_LIT("E-\""));
            str_append(&e->status_message_, path);
            str_append_cstr(&e->status_message_, "\": ");
            str_append(&e->status_message_, str_view(&error));
            str_free(&error);
            sheet_workbook_free(&wb);
            return;
        }
        str_free(&error);
        id = ed_create_empty_buffer(e);
        str_set(&ed_buffer_at(e, (size_t)id)->filename, path);
        editor_sheet_create(e, id, &wb, bytes, len);
    }
    Pane *pane = ed_cur_pane(e);
    pane->buffer_id = id;
    pane->cursor = (CursorPos){0};
    pane->scroll_row = 0;
    e->pending_g_ = false;
    str_clear(&e->status_message_);
}

static void sheet_action(void *ctx, EditorSheetInputAction action, int id, char arg) {
    EditorState *e = ctx;
    switch (action) {
        case EDITOR_SHEET_YANK: ed_sheet_yank(e, id, arg); break;
        case EDITOR_SHEET_PASTE: ed_sheet_paste(e, id); break;
        case EDITOR_SHEET_COMMAND: ed_enter_command(e); break;
        case EDITOR_SHEET_LEADER: ed_trigger_which_key(e); break;
        case EDITOR_SHEET_FIND_PROMPT:
            if (e->lua_) lua_env_do_string(e->lua_, "mep.sheet_find_prompt()");
            break;
    }
}

void ed_handle_sheet_grid_input(EditorState *e, bool visual) {
    SheetSession *session = ed_get_sheet_mutable(e, ed_cur_pane(e)->buffer_id);
    if (!session) {
        e->mode_ = EDITOR_MODE_NORMAL;
        return;
    }
    EditorSheetInput input = {&e->pending_g_, &e->status_message_, kMaxUndo, (int)e->leader_key_,
                              e->whichkey_bindings_.len != 0, e->ignore_case_, sheet_action, e};
    switch (editor_sheet_grid_input(session, &input, visual)) {
        case EDITOR_SHEET_NORMAL: e->mode_ = EDITOR_MODE_SHEET_NORMAL; break;
        case EDITOR_SHEET_INSERT: e->mode_ = EDITOR_MODE_SHEET_INSERT; break;
        case EDITOR_SHEET_VISUAL: e->mode_ = EDITOR_MODE_SHEET_VISUAL; break;
        case EDITOR_SHEET_STAY: break;
    }
}

void ed_handle_sheet_normal_input(EditorState *e) { ed_handle_sheet_grid_input(e, false); }
void ed_handle_sheet_visual_input(EditorState *e) { ed_handle_sheet_grid_input(e, true); }

void ed_push_undo_sheet(EditorState *e) {
    SheetSession *sess = ed_get_sheet_mutable(e, ed_cur_pane(e)->buffer_id);
    if (sess) editor_sheet_checkpoint(sess, kMaxUndo);
}

void ed_undo_sheet(EditorState *e) {
    SheetSession *sess = ed_get_sheet_mutable(e, ed_cur_pane(e)->buffer_id);
    if (sess && !editor_sheet_history_step(sess, false)) ed_set_status_message(e, SV_LIT("Already at oldest change"));
}

void ed_redo_sheet(EditorState *e) {
    SheetSession *sess = ed_get_sheet_mutable(e, ed_cur_pane(e)->buffer_id);
    if (sess && !editor_sheet_history_step(sess, true)) ed_set_status_message(e, SV_LIT("Already at newest change"));
}

void ed_sheet_begin_edit(EditorState *e, int id, EditorSheetEditStart how) {
    if (editor_sheet_begin_edit(ed_get_sheet_mutable(e, id), how, kMaxUndo)) e->mode_ = EDITOR_MODE_SHEET_INSERT;
}

void ed_sheet_commit_edit(EditorState *e, int id) {
    if (editor_sheet_commit_edit(ed_get_sheet_mutable(e, id)) && e->mode_ == EDITOR_MODE_SHEET_INSERT &&
        ed_cur_pane(e)->buffer_id == id) e->mode_ = EDITOR_MODE_SHEET_NORMAL;
}

void ed_handle_sheet_insert_input(EditorState *e) {
    SheetSession *sess = ed_get_sheet_mutable(e, ed_cur_pane(e)->buffer_id);
    if (!sess) e->mode_ = EDITOR_MODE_NORMAL;
    else if (editor_sheet_edit_input(sess) == EDITOR_SHEET_NORMAL) e->mode_ = EDITOR_MODE_SHEET_NORMAL;
}

int lua_sheet_current_buffer(const EditorState *e) { return ed_current_buffer_id((EditorState *)e); }
bool lua_sheet_resize_step(EditorState *e, const char *direction) { return ed_sheet_resize_step(e, sv_from_cstr(direction)); }
void lua_sheet_toggle_text(EditorState *e, int id) { ed_sheet_toggle_text(e, id); }
bool lua_sheet_apply(EditorState *e, int id, bool force) { return ed_sheet_apply_view_order(e, id, force); }
