// mep.picker_* -- the fuzzy picker overlay (editor_picker.c; the rest of
// the editor through editor_bridge.h).

#include "lua_bind_picker.h"

#include "editor_bridge.h"
#include "editor_state.h"
#include "lua_env.h"

#include "lauxlib.h"
#include "lua.h"

// mep.picker_set_selected(idx): move the open picker's highlighted row to the
// 1-indexed `idx` (clamped to range). Lets a picker that reopens itself after
// mutating its list -- e.g. the new-project wizard toggling a checkbox on
// Enter -- restore the row the user was on instead of snapping back to the top.
/**
 * @brief Implements mep.picker_set_selected(idx): sets the open picker's highlighted row (1-indexed, clamped).
 * @param L Lua state; arg 1 is the 1-indexed row to select.
 * @return Number of values pushed (0).
 */
int l_picker_set_selected(lua_State *L) {
    int idx = (int)luaL_checkinteger(L, 1) - 1;
    editor_picker_set_selected(lua_env_editor(L), idx);
    return 0;
}

// mep.picker_set_query(text): replace the open picker's query (and reset the
// highlight to the top row) without firing on_query_change -- the caller
// refreshes its own items. mep.projects_add_path's Tab completion is the
// first caller.
/**
 * @brief Implements mep.picker_set_query(text): replaces the open picker's query text.
 * @param L Lua state; arg 1 is the new query string.
 * @return Number of values pushed (0).
 */
int l_picker_set_query(lua_State *L) {
    editor_picker_set_query(lua_env_editor(L), luaL_checkstring(L, 1));
    return 0;
}

// mep.picker_is_open() -> true while the fuzzy picker overlay is up, so an
// async source (e.g. kBuiltinRunners' target loader) can tell its own
// picker is still showing before calling mep.picker_set_items.
/**
 * @brief Implements mep.picker_is_open(): reports whether the picker overlay is open.
 * @param L Lua state.
 * @return Number of values pushed (1: boolean).
 */
int l_picker_is_open(lua_State *L) {
    lua_pushboolean(L, editor_picker_is_open(lua_env_editor(L)));
    return 1;
}

// mep.picker_set_tabs(names, active): shows a tab strip above the open
// picker's prompt (names = array of labels, active = 1-indexed) -- see
// ed_set_picker_tabs. The caller swaps items itself (typically from
// on_key's "<Tab>"/"<S-Tab>"); pass {} to hide the strip.
/**
 * @brief Implements mep.picker_set_tabs(names, active): sets the open picker's tab-strip labels and 1-indexed active tab.
 * @param L Lua state; arg 1 array of label strings, arg 2 1-indexed active tab.
 * @return Number of values pushed (0).
 */
int l_picker_set_tabs(lua_State *L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    // Read before the tab list is collected, so its error allocates nothing.
    int active = (int)luaL_optinteger(L, 2, 1) - 1;
    StrList tabs = STRLIST_INIT;
    lua_Integer n = (lua_Integer)lua_rawlen(L, 1);
    for (lua_Integer i = 1; i <= n; i++) {
        lua_rawgeti(L, 1, i);
        if (lua_isstring(L, -1)) strlist_push_cstr(&tabs, lua_tostring(L, -1));
        lua_pop(L, 1);
    }
    editor_picker_set_tabs(lua_env_editor(L), &tabs, active);
    strlist_free(&tabs);
    return 0;
}

/**
 * @brief Implements mep.picker_close(): closes the open picker without invoking its on_select callback.
 * @param L Lua state.
 * @return Number of values pushed (0).
 */
int l_picker_close(lua_State *L) {
    editor_picker_close_discarding(lua_env_editor(L));
    return 0;
}

// mep.picker_set_hint(text): the open picker's own keys (its on_key
// Ctrl-letters, e.g. "C-a: add current dir"), drawn in the footer ahead
// of the standard Enter/Esc/C-n/C-p hint. Call right after picker_open --
// every open starts with no hint.
/**
 * @brief Implements mep.picker_set_hint(text): sets the open picker's footer key hint.
 * @param L Lua state; arg 1 is the hint text.
 * @return Number of values pushed (0).
 */
int l_picker_set_hint(lua_State *L) {
    bool replace_standard = lua_gettop(L) >= 2 && lua_toboolean(L, 2);
    editor_picker_set_hint(lua_env_editor(L), luaL_checkstring(L, 1), replace_standard);
    return 0;
}

// mep.picker_preview_file(path, max_lines, visual?): see ed_preview_file.
/**
 * @brief Implements mep.picker_preview_file(path, max_lines): loads a file's leading lines into the picker's preview column.
 * @param L Lua state; arg 1 is the file path, optional arg 2 the maximum line count (default 40).
 * @return Number of values pushed (0).
 */
int l_picker_preview_file(lua_State *L) {
    const char *path = luaL_checkstring(L, 1);
    int max_lines = (int)luaL_optinteger(L, 2, 40);
    editor_picker_preview_file(lua_env_editor(L), path, max_lines, lua_toboolean(L, 3));
    return 0;
}

/**
 * @brief Implements mep.picker_selected_data(): returns the highlighted picker item's data, or nil.
 */
int l_picker_selected_data(lua_State *L) {
    Str data = STR_INIT;
    if (!editor_picker_selected_data(lua_env_editor(L), &data)) {
        str_free(&data);
        return 0;
    }
    lua_pushlstring(L, str_cstr(&data), data.len);
    str_free(&data);
    return 1;
}

static void free_span_box(void *payload) { editor_picker_span_list_free((PickerHlSpanList *)payload); }

static void free_item_box(void *payload) { editor_picker_item_records_free((PickerItemRecordList *)payload); }

PickerHlSpanList *lua_picker_span_box(lua_State *L) {
    return (PickerHlSpanList *)lua_env_box_new(L, sizeof(PickerHlSpanList), free_span_box);
}

void lua_read_preview_spans(lua_State *L, int idx, PickerHlSpanList *out) {
    if (!lua_istable(L, idx)) return;
    lua_Integer n = (lua_Integer)lua_rawlen(L, idx);
    for (lua_Integer i = 1; i <= n; i++) {
        lua_rawgeti(L, idx, i);
        if (lua_istable(L, -1)) {
            lua_getfield(L, -1, "row");
            int row = (int)luaL_optinteger(L, -1, 1) - 1;
            lua_pop(L, 1);
            lua_getfield(L, -1, "col_start");
            int col_start = (int)luaL_optinteger(L, -1, 1) - 1;
            lua_pop(L, 1);
            lua_getfield(L, -1, "col_end");
            int col_end = (int)luaL_optinteger(L, -1, col_start + 2) - 1;
            lua_pop(L, 1);
            lua_getfield(L, -1, "hl");
            if (lua_isstring(L, -1)) {
                (void)array_push_zeroed(out, 1);
                PickerHlSpan *span = &array_last(out);
                span->row = row;
                span->col_start = col_start;
                span->col_end = col_end;
                str_set(&span->hl_group, sv_from_cstr(lua_tostring(L, -1)));
                lua_getfield(L, -2, "bg");
                span->bg = lua_toboolean(L, -1);
                lua_pop(L, 1);
            }
            lua_pop(L, 1);
        }
        lua_pop(L, 1);
    }
}

// Reads a Lua array of {col_start=, col_end=, hl=} spans (1-indexed,
// col_end exclusive, default one byte) at `idx` into `out`, all on `row`;
// spans without a highlight group are skipped.
static void read_picker_hl_spans(lua_State *L, int idx, int row, PickerHlSpanList *out) {
    lua_Integer n = (lua_Integer)lua_rawlen(L, idx);
    for (lua_Integer i = 1; i <= n; i++) {
        lua_rawgeti(L, idx, i);
        if (lua_istable(L, -1)) {
            lua_getfield(L, -1, "col_start");
            const int col_start = (int)luaL_optinteger(L, -1, 1) - 1;
            lua_pop(L, 1);
            lua_getfield(L, -1, "col_end");
            const int col_end = (int)luaL_optinteger(L, -1, col_start + 2) - 1;
            lua_pop(L, 1);
            lua_getfield(L, -1, "hl");
            const char *hl = lua_isstring(L, -1) ? lua_tostring(L, -1) : NULL;
            if (hl && hl[0] != '\0') {
                (void)array_push_zeroed(out, 1);
                PickerHlSpan *span = &array_last(out);
                span->row = row;
                span->col_start = col_start;
                span->col_end = col_end;
                str_set(&span->hl_group, sv_from_cstr(hl));
            }
            lua_pop(L, 1);
        }
        lua_pop(L, 1);
    }
}

// Reads a Lua array of items (each either a plain string, or a
// {display=, data=, hl=, key=} table) at stack index `idx` into `out`. `hl`
// (optional) is an array of {col_start=, col_end=, hl=} spans over
// `display` -- see read_picker_hl_spans above. `key` (optional) is the
// item's primary match text: items whose key matches the query rank above
// items that only match elsewhere in `display` (e.g. in a description
// column).
static void read_picker_items(lua_State *L, int idx, PickerItemRecordList *out) {
    lua_Integer n = (lua_Integer)lua_rawlen(L, idx);
    for (lua_Integer i = 1; i <= n; i++) {
        lua_rawgeti(L, idx, i);
        (void)array_push_zeroed(out, 1);
        PickerItemRecord *item = &array_last(out);
        if (lua_isstring(L, -1)) {
            const char *text = lua_tostring(L, -1);
            str_set(&item->display, sv_from_cstr(text));
            str_set(&item->data, sv_from_cstr(text));
        } else if (lua_istable(L, -1)) {
            lua_getfield(L, -1, "display");
            if (lua_isstring(L, -1)) str_set(&item->display, sv_from_cstr(lua_tostring(L, -1)));
            lua_pop(L, 1);
            lua_getfield(L, -1, "data");
            if (lua_isstring(L, -1)) str_set(&item->data, sv_from_cstr(lua_tostring(L, -1)));
            else str_set(&item->data, sv_make(item->display.ptr, item->display.len));
            lua_pop(L, 1);
            lua_getfield(L, -1, "hl");
            // `item` can move when `out` grows, but nothing is pushed while
            // its spans are read.
            if (lua_istable(L, -1)) read_picker_hl_spans(L, lua_gettop(L), 0, &item->spans);
            lua_pop(L, 1);
            lua_getfield(L, -1, "key");
            if (lua_isstring(L, -1)) str_set(&item->key, sv_from_cstr(lua_tostring(L, -1)));
            lua_pop(L, 1);
        }
        lua_pop(L, 1);
    }
}

static PickerItemRecordList *item_box(lua_State *L) {
    return (PickerItemRecordList *)lua_env_box_new(L, sizeof(PickerItemRecordList), free_item_box);
}

// mep.picker_open(title, items, on_select [, on_query_change [, on_key [,
// on_select_change]]]).
// on_key(key): fires on Ctrl+<letter> for any letter besides N/P (already
// reserved for next/prev) -- e.g. mep.projects()'s Ctrl-A for "add current
// directory". Pass nil for on_query_change (or on_key) to reach a later
// positional arg without one.
// on_select_change(data): fires with the newly-highlighted item's `data`
// every time the highlighted row changes -- arrow/Ctrl-N/Ctrl-P navigation,
// or the query narrowing to a different top match -- *before* Enter/Escape
// commit or cancel. Lets a picker live-preview each candidate as the cursor
// moves over it (e.g. mep.themes() re-tinting the UI live while browsing
// colorschemes), not just once on final selection.
/**
 * @brief Implements mep.picker_open(title, items, on_select, ...): opens the fuzzy picker overlay with the given items and callbacks.
 * @param L Lua state; arg 1 title string, arg 2 items array, arg 3 on_select function, optional arg 4 on_query_change, optional arg 5 on_key, optional arg 6 on_select_change, optional arg 7 raw_results bool.
 * @return Number of values pushed (0).
 */
int l_picker_open(lua_State *L) {
    const int top = lua_gettop(L);
    const char *title = luaL_checkstring(L, 1);
    luaL_checktype(L, 2, LUA_TTABLE);
    luaL_checktype(L, 3, LUA_TFUNCTION);
    PickerItemRecordList *items = item_box(L);
    read_picker_items(L, 2, items);
    lua_pushvalue(L, 3);
    int on_select = luaL_ref(L, LUA_REGISTRYINDEX);
    int on_query_change = LUA_NOREF;
    if (top >= 4 && lua_isfunction(L, 4)) {
        lua_pushvalue(L, 4);
        on_query_change = luaL_ref(L, LUA_REGISTRYINDEX);
    }
    int on_key = LUA_NOREF;
    if (top >= 5 && lua_isfunction(L, 5)) {
        lua_pushvalue(L, 5);
        on_key = luaL_ref(L, LUA_REGISTRYINDEX);
    }
    int on_select_change = LUA_NOREF;
    if (top >= 6 && lua_isfunction(L, 6)) {
        lua_pushvalue(L, 6);
        on_select_change = luaL_ref(L, LUA_REGISTRYINDEX);
    }
    // 7th arg (optional bool): raw_results -- see ed_open_picker's own
    // comment. Only mep.live_grep (kBuiltinPickerSources) passes true.
    bool raw_results = top >= 7 && lua_toboolean(L, 7);
    editor_picker_open(lua_env_editor(L), title, items, on_select, on_query_change == LUA_NOREF ? 0 : on_query_change,
                       on_key == LUA_NOREF ? 0 : on_key, on_select_change == LUA_NOREF ? 0 : on_select_change,
                       raw_results);
    lua_env_box_free(items);
    return 0;
}

/**
 * @brief Implements mep.picker_set_items(items): replaces the open picker's item list in place.
 * @param L Lua state; arg 1 is the array of items.
 * @return Number of values pushed (0).
 */
int l_picker_set_items(lua_State *L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    PickerItemRecordList *items = item_box(L);
    read_picker_items(L, 1, items);
    editor_picker_set_items(lua_env_editor(L), items);
    lua_env_box_free(items);
    return 0;
}

// mep.picker_set_preview(text [, spans]): sets the text shown in the
// picker's preview column (NVIM_PARITY_PLAN.md Phase 8 gap, closed) --
// see ed_set_picker_preview's own comment. Pass "" to hide the column
// again (e.g. a source whose highlighted item has nothing previewable).
// `spans` (optional) is an array of {row=, col_start=, col_end=, hl=}
// (1-indexed row/col_start, col_end exclusive -- same convention as
// mep.ts_captures) giving per-span syntax highlighting over `text`; a
// span's `row` indexes 1-based into `text` split on '\n'. A span with
// `bg = true` tints the background in its colour instead, leaving the text
// the colour the other spans give it. First consumer
// is kBuiltinPickerSources' mep.buffer_search (builtin_lua.c).
/**
 * @brief Implements mep.picker_set_preview(text, spans): sets (or clears) the picker's preview-column text and optional per-span syntax highlighting.
 * @param L Lua state; arg 1 is preview text, optional arg 2 highlight spans, optional arg 3 a glyph to draw large.
 * @return Number of values pushed (0).
 */
int l_picker_set_preview(lua_State *L) {
    size_t len = 0;
    const char *text = luaL_optlstring(L, 1, "", &len);
    lua_settop(L, 3);  // the box must not stand in for a missing argument
    PickerHlSpanList *spans = lua_picker_span_box(L);
    lua_read_preview_spans(L, 2, spans);
    const char *glyph = luaL_optstring(L, 3, "");
    editor_picker_set_preview(lua_env_editor(L), sv_make(text, len), spans, glyph);
    lua_env_box_free(spans);
    return 0;
}
