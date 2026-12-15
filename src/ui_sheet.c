// Spreadsheet slots, column menu and sheet mouse interaction. See ui_sheet.h.

#include "ui_sheet.h"

#include <math.h>

#include "base/str.h"
#include "editor_bridge.h"
#include "editor_state.h"
#include "gfx/input.h"
#include "gfx/platform.h"
#include "gfx/renderer2d.h"
#include "ui_globals.h"

// std::max / std::min with their operand order (the first argument wins a tie).
static float sheet_maxf(float a, float b) { return (a < b) ? b : a; }
static int sheet_maxi(int a, int b) { return (a < b) ? b : a; }
static int sheet_mini(int a, int b) { return (b < a) ? b : a; }

static bool sheet_point_in_rect(GfxVector2 p, GfxRectangle r) {
    return p.x >= r.x && p.x < r.x + r.width && p.y >= r.y && p.y < r.y + r.height;
}

void ui_sheet_open_column_menu(int buffer_id, int col) {
    SheetSession *sess = editor_sheet_find(g_ui_editor, buffer_id);
    if (sess) editor_sheet_open_menu(sess, col, UI_SHEET_MENU_VALUE_CAP, UI_SHEET_MENU_ROW_SCAN_CAP);
}

void ui_sheet_apply_column_menu_filter(int buffer_id) {
    SheetSession *sess = editor_sheet_find(g_ui_editor, buffer_id);
    if (!sess || sess->header_menu_col < 0) return;
    const int col = sess->header_menu_col;
    SheetFilter f;
    sheet_filter_init(&f);
    f.col = col;
    f.op = SHEET_FILTER_ONE_OF;
    size_t ticked = 0;
    for (size_t i = 0; i < sess->menu_values.len && i < sess->menu_checked.len; i++) {
        if (sess->menu_checked.items[i]) {
            strlist_push(&f.values, sv_from_cstr(str_cstr(&sess->menu_values.items[i].value)));
            ticked++;
        }
    }
    // Everything ticked is not a filter, it is the absence of one -- and
    // leaving it as an OneOf would quietly drop blank cells, which match
    // none of the listed values.
    if (ticked == sess->menu_values.len && !sess->menu_values_truncated) {
        editor_sheet_clear_filters(editor_sheet_find(g_ui_editor, buffer_id), col, &g_ui_editor->status_message_);
    } else {
        editor_sheet_filter(editor_sheet_find(g_ui_editor, buffer_id), &f, &g_ui_editor->status_message_);
    }
    sheet_filter_free(&f);
    ui_sheet_open_column_menu(buffer_id, -1);
}

void ui_sheet_build_slots(const SheetSession *sess, const SheetView *view, const SheetGeom *geom,
                          const SheetPaneMetrics *metrics, float grid_x, float grid_y, float grid_w, float grid_h,
                          SheetRowSlotList *rows, SheetColSlotList *cols) {
    rows->len = 0;
    cols->len = 0;
    const float col_header_h = (float)metrics->col_header_h;
    const float header_w = (float)metrics->header_w;
    const int display_count = sheet_display_count(view);
    const int freeze_rows = sheet_maxi(0, sheet_mini(view->freeze_rows, display_count));
    const int freeze_cols = sheet_maxi(0, view->freeze_cols);

    float ry = grid_y + col_header_h;
    int used = 0;
    for (int d = 0; d < freeze_rows; d++) {
        const int rh = sheet_display_row_height(geom, d);
        // Stop where sheet_measure_pane stopped: it caps the band so there
        // is always something left to scroll in, and the two must agree
        // about how many rows that was.
        if (used + rh > metrics->frozen_h) break;
        const SheetRowSlot slot = {d, sheet_row_at_display(view, d), ry, (float)rh};
        array_push(rows, slot);
        ry += (float)rh;
        used += rh;
    }
    const float body_top = grid_y + col_header_h + (float)metrics->frozen_h;
    const int visible_rows = sheet_visible_rows(geom, metrics->avail_h, sess->scroll_disp);
    for (int i = 0; i <= visible_rows; i++) {
        const int d = sess->scroll_disp + i;
        if (d >= display_count) break;
        const float ry2 = body_top + (float)sheet_row_offset_y(geom, sess->scroll_disp, d);
        if (ry2 > grid_y + grid_h) break;
        const SheetRowSlot slot = {d, sheet_row_at_display(view, d), ry2, (float)sheet_display_row_height(geom, d)};
        array_push(rows, slot);
    }

    float cx = grid_x + header_w;
    used = 0;
    for (int c = 0; c < freeze_cols; c++) {
        const int cw = sheet_col_width(geom, c);
        if (used + cw > metrics->frozen_w) break;
        const SheetColSlot slot = {c, cx, (float)cw};
        array_push(cols, slot);
        cx += (float)cw;
        used += cw;
    }
    const float body_left = grid_x + header_w + (float)metrics->frozen_w;
    const int visible_cols = sheet_visible_cols(geom, metrics->avail_w, sess->scroll_col);
    for (int i = 0; i <= visible_cols; i++) {
        const int c = sess->scroll_col + i;
        const float cx2 = body_left + (float)sheet_col_offset_x(geom, sess->scroll_col, c);
        if (cx2 > grid_x + grid_w) break;
        const SheetColSlot slot = {c, cx2, (float)sheet_col_width(geom, c)};
        array_push(cols, slot);
    }
}

// Editor::SheetSetColumnWidth / SheetSetRowHeightPx: the active view's stored size.
static void sheet_set_column_width(int buffer_id, int col, int px) {
    SheetView *sview = editor_sheet_active_view(editor_sheet_find(g_ui_editor, buffer_id));
    if (!sview || col < 0) return;
    sheet_set_col_width(sview, col, px);
}

static void sheet_set_row_height_px(int buffer_id, int row, int px) {
    SheetView *sview = editor_sheet_active_view(editor_sheet_find(g_ui_editor, buffer_id));
    if (!sview || row < 0) return;
    sheet_set_row_height(sview, row, px);
}

// The cell under the pointer, if it is over one (rows of -1 are not cells).
static bool sheet_cell_under(const SheetRowSlotList *row_slots, const SheetColSlotList *col_slots, GfxVector2 mouse,
                             int *out_row, int *out_col) {
    int found_row = -1, found_col = -1;
    for (size_t i = 0; i < row_slots->len; i++) {
        const SheetRowSlot *rs = &row_slots->items[i];
        if (rs->row >= 0 && mouse.y >= rs->y && mouse.y < rs->y + rs->h) found_row = rs->row;
    }
    for (size_t i = 0; i < col_slots->len; i++) {
        const SheetColSlot *cs = &col_slots->items[i];
        if (mouse.x >= cs->x && mouse.x < cs->x + cs->w) found_col = cs->col;
    }
    if (found_row < 0 || found_col < 0) return false;
    *out_row = found_row;
    *out_col = found_col;
    return true;
}

// The grab zone straddles each boundary, so a column can be grabbed from
// either side of its own edge.
#define SHEET_EDGE_GRAB 4.0f

// The body of ui_sheet_update_mouse once the slots are built; returns
// through every early exit so the caller frees the slot lists once.
static void sheet_mouse_in_grid(int buffer_id, SheetSession *sess, const SheetView *view,
                                const SheetPaneMetrics *metrics, GfxVector2 mouse, const SheetRowSlotList *row_slots,
                                const SheetColSlotList *col_slots) {
    const float header_w = (float)metrics->header_w;
    const float col_header_h = (float)metrics->col_header_h;
    const bool in_col_header = mouse.y < sess->grid_y + col_header_h;
    const bool in_row_header = mouse.x < sess->grid_x + header_w;
    const bool pressed = gfx_is_mouse_button_pressed(GFX_MOUSE_BUTTON_LEFT);
    const double now = gfx_get_time();

    // While a cell is being edited, a click inside it moves the caret to
    // the character under the pointer; a click anywhere else in the grid
    // keeps the edit, as leaving the cell by key does, and then does what
    // that click would have done anyway.
    if (sess->editing && pressed) {
        const GfxRectangle box = {sess->edit_box_x, sess->edit_box_y, sess->edit_box_w, sess->edit_box_h};
        if (sess->edit_box_w > 0 && sheet_point_in_rect(mouse, box)) {
            const float cw = sheet_maxf(1.0f, sess->edit_char_w);
            const int target = sess->edit_first_char + sheet_maxi(0, (int)lroundf((mouse.x - sess->edit_text_x) / cw));
            int byte = 0, chars = 0;
            const Str *et = &sess->edit_buffer;
            while (byte < (int)et->len && chars < target) {
                byte++;
                while (byte < (int)et->len && ((unsigned char)et->ptr[(size_t)byte] & 0xC0) == 0x80) byte++;
                chars++;
            }
            editor_sheet_set_caret(editor_sheet_find(g_ui_editor, buffer_id), byte);
            return;
        }
        editor_sheet_commit_edit_by_id(g_ui_editor, buffer_id);
    }

    if (in_col_header && !in_row_header) {
        for (size_t i = 0; i < col_slots->len; i++) {
            const SheetColSlot *cs = &col_slots->items[i];
            if (fabsf(mouse.x - (cs->x + cs->w)) > SHEET_EDGE_GRAB) continue;
            gfx_set_mouse_cursor(GFX_MOUSE_CURSOR_RESIZE_EW);
            if (pressed) {
                const bool dbl = g_sheet_last_edge_click_col == cs->col &&
                                 (now - g_sheet_last_edge_click_time) < UI_DOUBLE_CLICK_THRESHOLD_SEC;
                g_sheet_last_edge_click_col = cs->col;
                g_sheet_last_edge_click_row = -2;
                g_sheet_last_edge_click_time = now;
                if (dbl) {
                    // Double-clicking a boundary fits the column to its
                    // content, the gesture every spreadsheet has.
                    // (Editor::SheetRequestAutofit: DrawPane measures it.)
                    SheetSession *target = editor_sheet_find(g_ui_editor, buffer_id);
                    if (target) {
                        target->autofit_request = cs->col;
                        target->autofit_pending = true;
                    }
                } else {
                    sess->resizing_col = cs->col;
                    sess->resize_start_mouse = mouse.x;
                    sess->resize_start_size = sheet_stored_col_width(view, cs->col);
                }
            }
            return;
        }
        // Not on an edge: a click on the letter opens that column's menu
        // (and a second click on the same one closes it again).
        if (pressed) {
            for (size_t i = 0; i < col_slots->len; i++) {
                const SheetColSlot *cs = &col_slots->items[i];
                if (mouse.x < cs->x || mouse.x >= cs->x + cs->w) continue;
                ui_sheet_open_column_menu(buffer_id, sess->header_menu_col == cs->col ? -1 : cs->col);
                return;
            }
        }
        return;
    }

    if (in_row_header && !in_col_header) {
        for (size_t i = 0; i < row_slots->len; i++) {
            const SheetRowSlot *rs = &row_slots->items[i];
            if (rs->row < 0 || fabsf(mouse.y - (rs->y + rs->h)) > SHEET_EDGE_GRAB) continue;
            gfx_set_mouse_cursor(GFX_MOUSE_CURSOR_RESIZE_NS);
            if (pressed) {
                const bool dbl = g_sheet_last_edge_click_row == rs->row &&
                                 (now - g_sheet_last_edge_click_time) < UI_DOUBLE_CLICK_THRESHOLD_SEC;
                g_sheet_last_edge_click_row = rs->row;
                g_sheet_last_edge_click_col = -2;
                g_sheet_last_edge_click_time = now;
                if (dbl) {
                    // Double-clicking a row's edge fits it to its wrapped
                    // text; doing it again on a row already taller than one
                    // line puts it back to one.
                    if (sheet_stored_row_height(view, rs->row) > kSheetRowHeight) {
                        sheet_set_row_height_px(buffer_id, rs->row, kSheetRowHeight);
                    } else {
                        // Editor::SheetRequestRowFit.
                        SheetSession *target = editor_sheet_find(g_ui_editor, buffer_id);
                        if (target) {
                            target->rowfit_request = rs->row;
                            target->rowfit_pending = true;
                        }
                    }
                } else {
                    sess->resizing_row = rs->row;
                    sess->resize_start_mouse = mouse.y;
                    sess->resize_start_size = sheet_stored_row_height(view, rs->row);
                }
            }
            return;
        }
        return;
    }

    // The body. A press puts the cursor on the cell under the pointer and
    // arms a drag; dragging past that first cell turns the selection into
    // a Visual range, exactly as dragging in a text buffer does.
    int row = 0, col = 0;
    if (pressed && sheet_cell_under(row_slots, col_slots, mouse, &row, &col)) {
        if (sess->header_menu_col >= 0) ui_sheet_open_column_menu(buffer_id, -1);
        // A double-click on a cell edits it in place, caret after its value.
        static double last_cell_click = -1.0;
        static int last_cell_row = -1, last_cell_col = -1;
        const bool dbl =
            row == last_cell_row && col == last_cell_col && (now - last_cell_click) < UI_DOUBLE_CLICK_THRESHOLD_SEC;
        last_cell_click = dbl ? -1.0 : now;
        last_cell_row = row;
        last_cell_col = col;
        editor_sheet_cursor_from_mouse_by_id(g_ui_editor, buffer_id, row, col, false);
        if (dbl) {
            editor_sheet_begin_edit_at_end_by_id(g_ui_editor, buffer_id);
            return;
        }
        sess->drag_selecting = true;
        return;
    }
    if (sess->drag_selecting) {
        if (gfx_is_mouse_button_down(GFX_MOUSE_BUTTON_LEFT)) {
            if (sheet_cell_under(row_slots, col_slots, mouse, &row, &col))
                editor_sheet_cursor_from_mouse_by_id(g_ui_editor, buffer_id, row, col, true);
        } else {
            sess->drag_selecting = false;
        }
    }
}

void ui_sheet_update_mouse(void) {
    const EditorMode mode = g_ui_editor->mode_;
    if (mode != EDITOR_MODE_SHEET_NORMAL && mode != EDITOR_MODE_SHEET_VISUAL && mode != EDITOR_MODE_SHEET_INSERT) return;
    const int buffer_id = editor_current_buffer_id(g_ui_editor);
    SheetSession *sess = editor_sheet_find(g_ui_editor, buffer_id);
    if (!sess || sess->grid_w <= 0 || sess->grid_h <= 0) return;
    const SheetView *view = editor_sheet_ordered_view(editor_sheet_find(g_ui_editor, buffer_id));
    if (!view) return;
    const SheetGeom geom = sheet_make_geom(view, sess->zoom);
    const SheetPaneMetrics metrics = sheet_measure_pane(&geom, (int)sess->grid_w, (int)sess->grid_h);
    const GfxVector2 mouse = gfx_get_mouse_position();

    // A drag already in progress owns the pointer until the button comes
    // up, wherever it has wandered to -- a resize that stopped tracking
    // the moment the pointer left the header would be unusable.
    if (sess->resizing_col >= 0) {
        gfx_set_mouse_cursor(GFX_MOUSE_CURSOR_RESIZE_EW);
        if (gfx_is_mouse_button_down(GFX_MOUSE_BUTTON_LEFT)) {
            const float delta = (mouse.x - sess->resize_start_mouse) / sheet_maxf(0.01f, sess->zoom);
            sheet_set_column_width(buffer_id, sess->resizing_col, sess->resize_start_size + (int)lroundf(delta));
        } else {
            sess->resizing_col = -1;
        }
        return;
    }
    if (sess->resizing_row >= 0) {
        gfx_set_mouse_cursor(GFX_MOUSE_CURSOR_RESIZE_NS);
        if (gfx_is_mouse_button_down(GFX_MOUSE_BUTTON_LEFT)) {
            const float delta = (mouse.y - sess->resize_start_mouse) / sheet_maxf(0.01f, sess->zoom);
            sheet_set_row_height_px(buffer_id, sess->resizing_row, sess->resize_start_size + (int)lroundf(delta));
        } else {
            sess->resizing_row = -1;
        }
        return;
    }

    const GfxRectangle grid = {sess->grid_x, sess->grid_y, sess->grid_w, sess->grid_h};
    if (!sheet_point_in_rect(mouse, grid)) {
        if (sess->drag_selecting && !gfx_is_mouse_button_down(GFX_MOUSE_BUTTON_LEFT)) sess->drag_selecting = false;
        return;
    }

    SheetRowSlotList row_slots = ARRAY_INIT;
    SheetColSlotList col_slots = ARRAY_INIT;
    ui_sheet_build_slots(sess, view, &geom, &metrics, sess->grid_x, sess->grid_y, sess->grid_w, sess->grid_h,
                         &row_slots, &col_slots);
    sheet_mouse_in_grid(buffer_id, sess, view, &metrics, mouse, &row_slots, &col_slots);
    array_free(&row_slots);
    array_free(&col_slots);
}
