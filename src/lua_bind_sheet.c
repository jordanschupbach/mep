#include "lua_bind_sheet.h"

#include "editor_sheet.h"
#include "editor_state.h"
#include "lua_bind_terminal.h"

#include "lauxlib.h"
#include "lua.h"

#include <math.h>
#include <string.h>

static SheetSession *current_sheet(const EditorState *editor) {
    return editor_sheet_find(editor, lua_sheet_current_buffer(editor));
}

static SheetSession *require_sheet(lua_State *lua) {
    SheetSession *session = current_sheet(lua_binding_editor(lua));
    if (!session) luaL_error(lua, "not a spreadsheet buffer (open a .csv, .xlsx or .ods)");
    return session;
}

static int column_arg(lua_State *lua, int index) {
    if (lua_isnoneornil(lua, index)) return require_sheet(lua)->cursor_col;
    return (int)luaL_checkinteger(lua, index) - 1;
}

static int row_arg(lua_State *lua, int index) {
    if (lua_isnoneornil(lua, index)) return require_sheet(lua)->cursor_row;
    return (int)luaL_checkinteger(lua, index) - 1;
}

static void put_integer(lua_State *lua, const char *field, lua_Integer value) {
    lua_pushinteger(lua, value);
    lua_setfield(lua, -2, field);
}

static void put_number(lua_State *lua, const char *field, lua_Number value) {
    lua_pushnumber(lua, value);
    lua_setfield(lua, -2, field);
}

static void put_bool(lua_State *lua, const char *field, bool value) {
    lua_pushboolean(lua, value);
    lua_setfield(lua, -2, field);
}

static void put_string(lua_State *lua, const char *field, const Str *value) {
    lua_pushstring(lua, str_cstr(value));
    lua_setfield(lua, -2, field);
}

int l_sheet_next(lua_State *lua) {
    EditorState *editor = lua_binding_editor(lua);
    editor_sheet_switch(current_sheet(editor), true, &editor->status_message_);
    return 0;
}

int l_sheet_prev(lua_State *lua) {
    EditorState *editor = lua_binding_editor(lua);
    editor_sheet_switch(current_sheet(editor), false, &editor->status_message_);
    return 0;
}

int l_sheet_sort(lua_State *lua) {
    EditorState *editor = lua_binding_editor(lua);
    int col = column_arg(lua, 1);
    const char *name = luaL_optstring(lua, 2, "auto");
    SheetSortMode kind = SHEET_SORT_AUTO;
    if (!strcmp(name, "text") || !strcmp(name, "alpha")) kind = SHEET_SORT_TEXT;
    else if (!strcmp(name, "number") || !strcmp(name, "num") || !strcmp(name, "numeric")) kind = SHEET_SORT_NUMBER;
    SheetSort sort = {col, kind, lua_toboolean(lua, 3) != 0};
    editor_sheet_sort(current_sheet(editor), col, sort, &editor->status_message_);
    return 0;
}

int l_sheet_sort_clear(lua_State *lua) {
    EditorState *editor = lua_binding_editor(lua);
    editor_sheet_clear_sort(current_sheet(editor), &editor->status_message_);
    return 0;
}

int l_sheet_filter(lua_State *lua) {
    EditorState *editor = lua_binding_editor(lua);
    int col = column_arg(lua, 1);
    const char *op = luaL_checkstring(lua, 2);
    SheetFilterKind kind;
    const char *value = NULL;
    if (!strcmp(op, "oneof")) {
        luaL_checktype(lua, 3, LUA_TTABLE);
        kind = SHEET_FILTER_ONE_OF;
    } else {
        if (!sheet_parse_filter_op(sv_from_cstr(op), &kind)) return luaL_error(lua, "unknown filter operator '%s'", op);
        value = luaL_optstring(lua, 3, "");
    }

    SheetFilter filter;
    sheet_filter_init(&filter);
    filter.col = col;
    filter.op = kind;
    if (kind == SHEET_FILTER_ONE_OF) {
        lua_Integer count = (lua_Integer)lua_rawlen(lua, 3);
        for (lua_Integer i = 1; i <= count; ++i) {
            lua_rawgeti(lua, 3, i);
            if (lua_isstring(lua, -1)) strlist_push_cstr(&filter.values, lua_tostring(lua, -1));
            lua_pop(lua, 1);
        }
    } else {
        str_set(&filter.value, sv_from_cstr(value));
    }
    editor_sheet_filter(current_sheet(editor), &filter, &editor->status_message_);
    sheet_filter_free(&filter);
    return 0;
}

int l_sheet_filter_clear(lua_State *lua) {
    EditorState *editor = lua_binding_editor(lua);
    int col = lua_isnoneornil(lua, 1) ? -1 : (int)luaL_checkinteger(lua, 1) - 1;
    editor_sheet_clear_filters(current_sheet(editor), col, &editor->status_message_);
    return 0;
}

int l_sheet_freeze(lua_State *lua) {
    EditorState *editor = lua_binding_editor(lua);
    bool default_rows = lua_isnoneornil(lua, 1);
    int rows = default_rows ? -1 : (int)luaL_checkinteger(lua, 1);
    int cols = lua_isnoneornil(lua, 2) ? (default_rows ? -1 : 0) : (int)luaL_checkinteger(lua, 2);
    editor_sheet_freeze(current_sheet(editor), rows, cols, &editor->status_message_);
    return 0;
}

int l_sheet_zoom(lua_State *lua) {
    EditorState *editor = lua_binding_editor(lua);
    if (!lua_isnoneornil(lua, 1)) {
        double factor = luaL_checknumber(lua, 1);
        if (factor <= 0.0) return luaL_error(lua, "zoom factor must be positive");
        editor_sheet_zoom(current_sheet(editor), (float)factor, false, &editor->status_message_);
    }
    lua_pushnumber(lua, (double)require_sheet(lua)->zoom);
    return 1;
}

int l_sheet_zoom_reset(lua_State *lua) {
    EditorState *editor = lua_binding_editor(lua);
    editor_sheet_zoom(current_sheet(editor), 1.0f, true, &editor->status_message_);
    return 0;
}

int l_sheet_autofit(lua_State *lua) {
    int col = lua_isnoneornil(lua, 1) ? -1 : (int)luaL_checkinteger(lua, 1) - 1;
    SheetSession *session = current_sheet(lua_binding_editor(lua));
    if (session) {
        session->autofit_request = col;
        session->autofit_pending = true;
    }
    return 0;
}

int l_sheet_fit_rows(lua_State *lua) {
    int row = lua_isnoneornil(lua, 1) ? -1 : (int)luaL_checkinteger(lua, 1) - 1;
    SheetSession *session = current_sheet(lua_binding_editor(lua));
    if (session) {
        session->rowfit_request = row;
        session->rowfit_pending = true;
    }
    return 0;
}

int l_sheet_wrap(lua_State *lua) {
    EditorState *editor = lua_binding_editor(lua);
    SheetSession *session = current_sheet(editor);
    editor_sheet_toggle_wrap(session, &editor->status_message_);
    const SheetView *view = editor_sheet_ordered_view(session);
    lua_pushboolean(lua, view && view->wrapped);
    return 1;
}

int l_sheet_resize_step(lua_State *lua) {
    const char *direction = luaL_checkstring(lua, 1);
    lua_pushboolean(lua, lua_sheet_resize_step(lua_binding_editor(lua), direction));
    return 1;
}

int l_sheet_toggle_text(lua_State *lua) {
    EditorState *editor = lua_binding_editor(lua);
    lua_sheet_toggle_text(editor, lua_sheet_current_buffer(editor));
    lua_pushboolean(lua, current_sheet(editor) != NULL);
    return 1;
}

int l_sheet_col_width(lua_State *lua) {
    SheetSession *session = current_sheet(lua_binding_editor(lua));
    int col = column_arg(lua, 1);
    if (!lua_isnoneornil(lua, 2)) {
        int width = (int)luaL_checkinteger(lua, 2);
        SheetView *view = editor_sheet_active_view(session);
        if (view && col >= 0) sheet_set_col_width(view, col, width);
    }
    const SheetView *view = editor_sheet_ordered_view(session);
    lua_pushinteger(lua, view ? sheet_stored_col_width(view, col) : kSheetColWidth);
    return 1;
}

int l_sheet_row_height(lua_State *lua) {
    SheetSession *session = current_sheet(lua_binding_editor(lua));
    int row = row_arg(lua, 1);
    if (!lua_isnoneornil(lua, 2)) {
        int height = (int)luaL_checkinteger(lua, 2);
        SheetView *view = editor_sheet_active_view(session);
        if (view && row >= 0) sheet_set_row_height(view, row, height);
    }
    const SheetView *view = editor_sheet_ordered_view(session);
    lua_pushinteger(lua, view ? sheet_stored_row_height(view, row) : kSheetRowHeight);
    return 1;
}

int l_sheet_stats(lua_State *lua) {
    EditorState *editor = lua_binding_editor(lua);
    SheetSession *session = require_sheet(lua);
    int col = column_arg(lua, 1);
    editor_sheet_report_stats(session, col, editor->mode_ == EDITOR_MODE_SHEET_VISUAL, &editor->status_message_);
    const SheetView *view = editor_sheet_ordered_view(session);
    if (!view) return 0;
    SheetColumnStats stats = sheet_compute_stats(&session->wb, session->active_sheet, view, col,
                                                 view->freeze_rows, sheet_display_count(view) - 1);
    lua_newtable(lua);
    put_integer(lua, "count", stats.count);
    put_integer(lua, "nonempty", stats.nonempty);
    put_integer(lua, "numeric", stats.numeric);
    put_integer(lua, "distinct", stats.distinct);
    put_number(lua, "sum", stats.sum);
    put_number(lua, "mean", stats.mean);
    put_number(lua, "min", stats.min);
    put_number(lua, "max", stats.max);
    return 1;
}

int l_sheet_find(lua_State *lua) {
    EditorState *editor = lua_binding_editor(lua);
    const char *query = luaL_optstring(lua, 1, "");
    bool forward = lua_isnoneornil(lua, 2) || lua_toboolean(lua, 2);
    lua_pushboolean(lua, editor_sheet_find_cell(current_sheet(editor), sv_from_cstr(query),
                                               editor->ignore_case_, forward, &editor->status_message_));
    return 1;
}

int l_sheet_apply(lua_State *lua) {
    EditorState *editor = lua_binding_editor(lua);
    lua_pushboolean(lua, lua_sheet_apply(editor, lua_sheet_current_buffer(editor), lua_toboolean(lua, 1) != 0));
    return 1;
}

int l_sheet_info(lua_State *lua) {
    SheetSession *session = require_sheet(lua);
    const SheetView *view = editor_sheet_ordered_view(session);
    lua_newtable(lua);
    put_integer(lua, "sheet", session->active_sheet + 1);
    put_integer(lua, "sheets", (lua_Integer)session->wb.sheets.len);
    put_integer(lua, "cursor_row", session->cursor_row + 1);
    put_integer(lua, "cursor_col", session->cursor_col + 1);
    put_integer(lua, "scroll_display", session->scroll_disp + 1);
    put_integer(lua, "menu_col", session->header_menu_col + 1);
    put_integer(lua, "grid_x", (lua_Integer)lroundf(session->grid_x));
    put_integer(lua, "grid_y", (lua_Integer)lroundf(session->grid_y));
    put_integer(lua, "grid_w", (lua_Integer)lroundf(session->grid_w));
    put_integer(lua, "grid_h", (lua_Integer)lroundf(session->grid_h));
    if (view) {
        SheetGeom geom = sheet_make_geom(view, session->zoom);
        SheetPaneMetrics metrics = sheet_measure_pane(&geom, (int)session->grid_w, (int)session->grid_h);
        put_integer(lua, "header_w", metrics.header_w);
        put_integer(lua, "col_header_h", metrics.col_header_h);
        put_integer(lua, "frozen_w", metrics.frozen_w);
        put_integer(lua, "frozen_h", metrics.frozen_h);
    }
    put_integer(lua, "scroll_col", session->scroll_col + 1);
    put_bool(lua, "editing", session->editing);
    put_string(lua, "edit_text", &session->edit_buffer);
    put_integer(lua, "edit_caret", session->edit_cursor);
    put_integer(lua, "edit_box_x", (lua_Integer)lroundf(session->edit_box_x));
    put_integer(lua, "edit_box_y", (lua_Integer)lroundf(session->edit_box_y));
    put_integer(lua, "edit_box_w", (lua_Integer)lroundf(session->edit_box_w));
    put_integer(lua, "edit_box_h", (lua_Integer)lroundf(session->edit_box_h));
    put_integer(lua, "edit_text_x", (lua_Integer)lroundf(session->edit_text_x));
    put_number(lua, "edit_char_w", (double)session->edit_char_w);
    put_number(lua, "zoom", (double)session->zoom);
    if (session->wb.sheets.len) {
        const Sheet *sheet = &session->wb.sheets.items[session->active_sheet];
        put_integer(lua, "max_row", sheet->max_row + 1);
        put_integer(lua, "max_col", sheet->max_col + 1);
    }
    if (view) {
        put_integer(lua, "visible_rows", view->visible_rows);
        put_integer(lua, "total_rows", view->total_rows);
        put_integer(lua, "freeze_rows", view->freeze_rows);
        put_integer(lua, "freeze_cols", view->freeze_cols);
        put_integer(lua, "filters", (lua_Integer)view->filters.len);
        put_integer(lua, "sort_col", view->sort.col < 0 ? 0 : view->sort.col + 1);
        put_bool(lua, "sort_desc", view->sort.descending);
        put_integer(lua, "col_width", sheet_stored_col_width(view, session->cursor_col));
        put_integer(lua, "row_height", sheet_stored_row_height(view, session->cursor_row));
        Str summary = sheet_view_summary(view);
        put_string(lua, "summary", &summary);
        str_free(&summary);
        lua_newtable(lua);
        int count = sheet_display_count(view);
        if (count > 500) count = 500;
        for (int i = 0; i < count; ++i) {
            lua_pushinteger(lua, sheet_row_at_display(view, i) + 1);
            lua_rawseti(lua, -2, i + 1);
        }
        lua_setfield(lua, -2, "display_rows");
    }
    return 1;
}

int l_sheet_cell(lua_State *lua) {
    SheetSession *session = require_sheet(lua);
    int row = row_arg(lua, 1);
    int col = column_arg(lua, 2);
    SheetValue value;
    sheet_evaluate_cell(&session->wb, session->active_sheet, row, col, &value);
    Str text = sheet_format_value(&value);
    sheet_value_free(&value);
    lua_pushstring(lua, str_cstr(&text));
    str_free(&text);
    return 1;
}
