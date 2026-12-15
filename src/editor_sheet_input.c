#include "editor_sheet.h"

#include "gfx/input.h"

#include <math.h>

static int nonnegative(int value) { return value < 0 ? 0 : value; }

static bool held(GfxKey key) {
    return gfx_is_key_pressed(key) || gfx_is_key_pressed_repeat(key);
}

static bool alt_down(void) {
    return gfx_is_key_down(GFX_KEY_LEFT_ALT) || gfx_is_key_down(GFX_KEY_RIGHT_ALT);
}

static bool shift_down(void) {
    return gfx_is_key_down(GFX_KEY_LEFT_SHIFT) || gfx_is_key_down(GFX_KEY_RIGHT_SHIFT);
}

static bool control_down(void) {
    return gfx_is_key_down(GFX_KEY_LEFT_CONTROL) || gfx_is_key_down(GFX_KEY_RIGHT_CONTROL);
}

static bool enter_pressed(void) {
    return gfx_is_key_pressed(GFX_KEY_ENTER) || gfx_is_key_pressed(GFX_KEY_KP_ENTER);
}

static void drain_chars(void) {
    while (gfx_get_char_pressed() > 0) {}
}

bool editor_sheet_begin_edit(SheetSession *session, EditorSheetEditStart where, size_t undo_limit) {
    if (!session || !session->wb.sheets.len) return false;
    session->header_menu_col = -1;
    editor_sheet_checkpoint(session, undo_limit);
    const Sheet *sheet = &session->wb.sheets.items[session->active_sheet];
    const Cell *cell = sheet_find_cell(sheet, session->cursor_row, session->cursor_col);
    str_set(&session->edit_buffer, where == EDITOR_SHEET_EDIT_REPLACE || !cell ? SV_LIT("") : str_view(&cell->raw));
    session->edit_cursor = where == EDITOR_SHEET_EDIT_START ? 0 : (int)session->edit_buffer.len;
    session->editing = true;
    session->has_selection = false;
    return true;
}

bool editor_sheet_commit_edit(SheetSession *session) {
    if (!session || !session->editing) return false;
    sheet_set_cell_raw(&session->wb, session->active_sheet, session->cursor_row, session->cursor_col,
                       str_view(&session->edit_buffer));
    session->modified = true;
    session->editing = false;
    SheetView *view = editor_sheet_active_view(session);
    if (view) sheet_mark_order_dirty(view);
    return true;
}

static bool continuation(const Str *text, size_t at) {
    return ((unsigned char)text->ptr[at] & 0xc0) == 0x80;
}

static size_t prev_boundary(const Str *text, size_t at) {
    if (!at) return 0;
    --at;
    while (at > 0 && continuation(text, at)) --at;
    return at;
}

static size_t next_boundary(const Str *text, size_t at) {
    if (at >= text->len) return text->len;
    ++at;
    while (at < text->len && continuation(text, at)) ++at;
    return at;
}

static size_t caret_offset(const Str *text, int offset) {
    size_t at = (size_t)nonnegative(offset);
    return at <= text->len ? at : text->len;
}

void editor_sheet_set_caret(SheetSession *session, int byte_offset) {
    if (!session || !session->editing) return;
    size_t at = caret_offset(&session->edit_buffer, byte_offset);
    while (at > 0 && at < session->edit_buffer.len && continuation(&session->edit_buffer, at)) --at;
    session->edit_cursor = (int)at;
}

static void type_in_cell(SheetSession *session, bool newline) {
    Str *text = &session->edit_buffer;
    size_t caret = caret_offset(text, session->edit_cursor);
    if (newline) {
        str_insert(text, caret, SV_LIT("\n"));
        ++caret;
    }
    for (int cp = gfx_get_char_pressed(); cp > 0; cp = gfx_get_char_pressed()) {
        if (cp < 32 || cp == 127) continue;
        char bytes[4];
        size_t len = utf8_encode((uint32_t)cp, bytes);
        str_insert(text, caret, sv_make(bytes, len));
        caret += len;
    }
    if (held(GFX_KEY_BACKSPACE) && caret > 0) {
        size_t from = prev_boundary(text, caret);
        str_erase(text, from, caret - from);
        caret = from;
    }
    if (held(GFX_KEY_DELETE) && caret < text->len) str_erase(text, caret, next_boundary(text, caret) - caret);
    if (held(GFX_KEY_LEFT)) caret = prev_boundary(text, caret);
    if (held(GFX_KEY_RIGHT)) caret = next_boundary(text, caret);
    if (gfx_is_key_pressed(GFX_KEY_HOME)) caret = 0;
    if (gfx_is_key_pressed(GFX_KEY_END)) caret = text->len;
    session->edit_cursor = (int)caret;
}

EditorSheetInputResult editor_sheet_edit_input(SheetSession *session) {
    bool alt = alt_down();
    int rows = 0, cols = 0;
    if (gfx_is_key_pressed(GFX_KEY_ESCAPE)) {
        // Escape commits without moving.
    } else if (enter_pressed() && !alt) {
        rows = shift_down() ? -1 : 1;
    } else if (gfx_is_key_pressed(GFX_KEY_TAB)) {
        cols = shift_down() ? -1 : 1;
    } else if (held(GFX_KEY_UP)) {
        rows = -1;
    } else if (held(GFX_KEY_DOWN)) {
        rows = 1;
    } else {
        type_in_cell(session, gfx_is_key_pressed(GFX_KEY_ENTER) && alt);
        return EDITOR_SHEET_STAY;
    }
    bool committed = editor_sheet_commit_edit(session);
    if (rows) {
        SheetView *view = editor_sheet_active_view(session);
        if (view) editor_sheet_move_rows(session, view, rows);
        else session->cursor_row = nonnegative(session->cursor_row + rows);
    }
    session->cursor_col = nonnegative(session->cursor_col + cols);
    drain_chars();
    return committed ? EDITOR_SHEET_NORMAL : EDITOR_SHEET_STAY;
}

void editor_sheet_switch(SheetSession *session, bool next, Str *status) {
    if (!session || session->wb.sheets.len < 2) return;
    int count = (int)session->wb.sheets.len;
    session->active_sheet = (session->active_sheet + (next ? 1 : count - 1)) % count;
    editor_sheet_clamp_after_swap(session);
    str_clear(status);
    str_appendf(status, "-- %s --", str_cstr(&session->wb.sheets.items[session->active_sheet].name));
}

void editor_sheet_zoom(SheetSession *session, float factor, bool reset, Str *status) {
    if (!session) return;
    session->zoom = reset ? 1.0f : sheet_clamp_zoom(session->zoom * factor);
    str_clear(status);
    str_appendf(status, "sheet zoom %d%%", (int)lroundf(session->zoom * 100.0f));
}

static void resize_or_move(SheetSession *session, SheetView *view, const EditorSheetInput *input, bool visual, bool alt) {
    if (alt) {
        bool all = shift_down();
        if (held(GFX_KEY_LEFT)) editor_sheet_step_col_width(session, -kSheetColWidthStep, all, visual, input->status);
        if (held(GFX_KEY_RIGHT)) editor_sheet_step_col_width(session, kSheetColWidthStep, all, visual, input->status);
        if (held(GFX_KEY_UP)) editor_sheet_step_row_height(session, -kSheetRowHeightStep, all, visual, input->status);
        if (held(GFX_KEY_DOWN)) editor_sheet_step_row_height(session, kSheetRowHeightStep, all, visual, input->status);
    } else if (visual || !session->pending_y) {
        if (held(GFX_KEY_H) || held(GFX_KEY_LEFT)) session->cursor_col = nonnegative(session->cursor_col - 1);
        if (held(GFX_KEY_L) || held(GFX_KEY_RIGHT)) ++session->cursor_col;
        if (held(GFX_KEY_J) || held(GFX_KEY_DOWN)) editor_sheet_move_rows(session, view, 1);
        if (held(GFX_KEY_K) || held(GFX_KEY_UP)) editor_sheet_move_rows(session, view, -1);
    }
}

static void dispatch(const EditorSheetInput *input, const SheetSession *session, EditorSheetInputAction action, char arg) {
    input->action(input->context, action, session->buffer_id, arg);
}

static bool grid_motion(SheetSession *session, SheetView *view, const EditorSheetInput *input, int cp) {
    const Sheet *sheet = &session->wb.sheets.items[session->active_sheet];
    if (cp == 'g') {
        if (*input->pending_g) session->cursor_row = nonnegative(sheet_row_at_display(view, 0));
        *input->pending_g = !*input->pending_g;
        return true;
    }
    *input->pending_g = false;
    switch (cp) {
        case 'G': {
            int last = sheet_row_at_display(view, sheet_display_count(view) - 1);
            session->cursor_row = last < 0 ? sheet->max_row : last;
            return true;
        }
        case '+': editor_sheet_zoom(session, kSheetZoomStep, false, input->status); return true;
        case '-': editor_sheet_zoom(session, 1.0f / kSheetZoomStep, false, input->status); return true;
        case '=': editor_sheet_zoom(session, 1.0f, true, input->status); return true;
        case '0': session->cursor_col = 0; return true;
        case '$': session->cursor_col = sheet->max_col; return true;
        default: return false;
    }
}

static void clear_cells(SheetSession *session, SheetView *view, const int *rows, size_t count,
                        int first, int last, size_t undo_limit) {
    editor_sheet_checkpoint(session, undo_limit);
    for (size_t i = 0; i < count; ++i)
        for (int col = first; col <= last; ++col)
            sheet_set_cell_raw(&session->wb, session->active_sheet, rows[i], col, SV_LIT(""));
    sheet_mark_order_dirty(view);
    session->modified = true;
}

static void visual_yank(SheetSession *session, SheetView *view, const EditorSheetInput *input, bool clear) {
    SheetIntList rows = {0};
    sheet_display_range_rows(view, session->sel_anchor_row, session->cursor_row, &rows);
    int first = session->sel_anchor_col, last = session->cursor_col;
    if (first > last) {
        first = session->cursor_col;
        last = session->sel_anchor_col;
    }
    dispatch(input, session, EDITOR_SHEET_YANK, 'v');
    if (clear) clear_cells(session, view, rows.items, rows.len, first, last, input->undo_limit);
    session->has_selection = false;
    if (rows.len) session->cursor_row = rows.items[0];
    session->cursor_col = first;
    array_free(&rows);
}

static void control_keys(SheetSession *session, SheetView *view, const EditorSheetInput *input) {
    if (!control_down()) return;
    if (gfx_is_key_pressed(GFX_KEY_R) && !editor_sheet_history_step(session, true))
        str_set(input->status, SV_LIT("Already at newest change"));
    if (gfx_is_key_pressed(GFX_KEY_PAGE_DOWN)) editor_sheet_switch(session, true, input->status);
    if (gfx_is_key_pressed(GFX_KEY_PAGE_UP)) editor_sheet_switch(session, false, input->status);
    if (held(GFX_KEY_D) || held(GFX_KEY_U)) {
        SheetGeom geom = sheet_make_geom(view, session->zoom);
        SheetPaneMetrics metrics = sheet_measure_pane(&geom, session->viewport_w, session->viewport_h);
        int page = sheet_visible_rows(&geom, metrics.avail_h, session->scroll_disp) / 2;
        if (page < 1) page = 1;
        editor_sheet_move_rows(session, view, held(GFX_KEY_D) ? page : -page);
    }
}

static bool begin_edit(SheetSession *session, const EditorSheetInput *input, EditorSheetEditStart where) {
    *input->pending_g = false;
    return editor_sheet_begin_edit(session, where, input->undo_limit);
}

static EditorSheetInputResult normal_command(SheetSession *session, SheetView *view,
                                               const EditorSheetInput *input, int cp) {
    switch (cp) {
        case 'y': session->pending_y = true; break;
        case 'Y': dispatch(input, session, EDITOR_SHEET_YANK, 'r'); break;
        case 'p': case 'P': dispatch(input, session, EDITOR_SHEET_PASTE, 0); break;
        case 'n': case 'N':
            editor_sheet_find_cell(session, SV_LIT(""), input->ignore_case, cp == 'n', input->status);
            break;
        case 'i': case 'a': case 'c': case 's': {
            EditorSheetEditStart where = cp == 'i' ? EDITOR_SHEET_EDIT_START :
                                        cp == 'a' ? EDITOR_SHEET_EDIT_END : EDITOR_SHEET_EDIT_REPLACE;
            if (begin_edit(session, input, where)) return EDITOR_SHEET_INSERT;
            break;
        }
        case 'v':
            session->has_selection = true;
            session->sel_anchor_row = session->cursor_row;
            session->sel_anchor_col = session->cursor_col;
            return EDITOR_SHEET_VISUAL;
        case 'x': case 'd': {
            dispatch(input, session, EDITOR_SHEET_YANK, 'c');
            int col = session->cursor_col;
            clear_cells(session, view, &session->cursor_row, 1, col, col, input->undo_limit);
            break;
        }
        case 'u':
            if (!editor_sheet_history_step(session, false)) str_set(input->status, SV_LIT("Already at oldest change"));
            break;
    }
    return EDITOR_SHEET_STAY;
}

EditorSheetInputResult editor_sheet_grid_input(SheetSession *session, const EditorSheetInput *input, bool visual) {
    SheetView *view = editor_sheet_active_view(session);
    if (!view) return visual ? EDITOR_SHEET_NORMAL : EDITOR_SHEET_STAY;
    bool alt = alt_down();
    resize_or_move(session, view, input, visual, alt);
    if (!visual && !alt && enter_pressed()) {
        bool editing = begin_edit(session, input, EDITOR_SHEET_EDIT_END);
        drain_chars();
        return editing ? EDITOR_SHEET_INSERT : EDITOR_SHEET_STAY;
    }

    for (int cp = gfx_get_char_pressed(); cp > 0; cp = gfx_get_char_pressed()) {
        if (!visual) {
            if (session->pending_y) {
                session->pending_y = false;
                if (cp == 'y' || cp == 'l') dispatch(input, session, EDITOR_SHEET_YANK, cp == 'y' ? 'r' : 'c');
                continue;
            }
            if (cp != 'y' && cp != 'Y' && cp != 'p' && cp != 'P') {
                if (cp == ':') {
                    dispatch(input, session, EDITOR_SHEET_COMMAND, 0);
                    return EDITOR_SHEET_STAY;
                }
                if (cp == input->leader && input->has_leader) {
                    dispatch(input, session, EDITOR_SHEET_LEADER, 0);
                    return EDITOR_SHEET_STAY;
                }
                if (cp == '/') {
                    *input->pending_g = false;
                    dispatch(input, session, EDITOR_SHEET_FIND_PROMPT, 0);
                    return EDITOR_SHEET_STAY;
                }
            }
        }
        if (grid_motion(session, view, input, cp)) continue;
        if (visual) {
            if (cp == 'y' || cp == 'x' || cp == 'd') {
                visual_yank(session, view, input, cp != 'y');
                return EDITOR_SHEET_NORMAL;
            }
        } else {
            EditorSheetInputResult result = normal_command(session, view, input, cp);
            if (result != EDITOR_SHEET_STAY) return result;
        }
    }
    if (visual) {
        for (GfxKey key = gfx_get_key_pressed(); key != GFX_KEY_NONE; key = gfx_get_key_pressed()) {
            if (key == GFX_KEY_ESCAPE) {
                session->has_selection = false;
                return EDITOR_SHEET_NORMAL;
            }
        }
    } else {
        control_keys(session, view, input);
    }
    return EDITOR_SHEET_STAY;
}

static int wheel_steps(float *remainder, float delta, float units) {
    *remainder += delta * units;
    int steps = (int)*remainder;
    *remainder -= (float)steps;
    return steps;
}

void editor_sheet_wheel(SheetSession *session, float dx, float dy, float *row_remainder, float *col_remainder,
                        float row_units, float col_units, Str *status) {
    SheetView *view = editor_sheet_active_view(session);
    if (!view) return;
    if (control_down()) {
        if (dy != 0.0f) editor_sheet_zoom(session, dy > 0.0f ? kSheetZoomStep : 1.0f / kSheetZoomStep, false, status);
        return;
    }
    if (dy != 0.0f) editor_sheet_move_rows(session, view, wheel_steps(row_remainder, -dy, row_units));
    if (dx != 0.0f) session->cursor_col = nonnegative(session->cursor_col + wheel_steps(col_remainder, dx, col_units));
}
