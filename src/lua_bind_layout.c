// mep.* panes, tabs, splits, layouts and the window chrome (tab bar,
// status bar, pane bar, menu bar); the C++ editor through editor_bridge.h.

#include "lua_bind_layout.h"

#include "editor_bridge.h"
#include "editor_state.h"
#include "lua_env.h"

#include "lauxlib.h"
#include "lua.h"

// mep.nav_pane(direction): moves focus to the pane best positioned
// "left"/"down"/"up"/"right" of the active one; a no-op if there's none.
/**
 * @brief Implements mep.nav_pane(direction): moves focus to the neighboring pane in the given direction, if any.
 * @param L Lua state; arg 1 is the direction ("left"/"down"/"up"/"right").
 * @return Number of values pushed (0).
 */
int l_nav_pane(lua_State *L) {
    const char *arg = luaL_checkstring(L, 1);
    editor_pane_navigate(lua_env_editor(L), arg);
    return 0;
}

// mep.focus_top_left_pane(): moves focus to the topmost, then leftmost,
// pane in the active tab's split layout -- used by the file tree so a
// click always opens near the tree rather than in whatever pane was last
// active before the sidebar took focus.
/**
 * @brief Implements mep.focus_top_left_pane(): moves focus to the topmost, then leftmost, pane in the active tab's split layout.
 * @param L Lua state.
 * @return Number of values pushed (0).
 */
int l_focus_top_left_pane(lua_State *L) {
    editor_pane_focus_top_left(lua_env_editor(L));
    return 0;
}

// mep.current_tab_id() -> the active tab's stable id (Tab::id) -- unlike
// its index, unchanged by :tabdelete/:tabnew around it, so a script can
// key per-tab state on it (kBuiltinTabTerminal's tab -> terminal map).
/**
 * @brief Implements mep.current_tab_id(): returns the active tab's stable id.
 * @param L Lua state.
 * @return Number of values pushed (1: the tab id).
 */
int l_current_tab_id(lua_State *L) {
    lua_pushinteger(L, editor_active_tab_id(lua_env_editor(L)));
    return 1;
}

// mep.current_pane_id() -> the focused pane's id in the active tab; pair
// with mep.pane_focus(id) to come back to it after a split/close moved
// focus elsewhere.
/**
 * @brief Implements mep.current_pane_id(): returns the active pane's id.
 * @param L Lua state.
 * @return Number of values pushed (1: the pane id).
 */
int l_current_pane_id(lua_State *L) {
    lua_pushinteger(L, editor_active_pane_id(lua_env_editor(L)));
    return 1;
}

// mep.vsplit_right(path): opens `path` in a new vertical-split pane to
// the RIGHT of the focused one (focused afterward) -- the mirror image
// of a bare `:vsplit path`/mep.cmd('vsplit') (which, matching vim's own
// default splitright=off, opens to the left). No ex-command/`:` spelling
// of this exists since nothing else in mep needs it today; added for the
// org-mode Run button's output preview (kBuiltinRunButton, main.cpp),
// which reads left-to-right (source on the left, result on the right)
// better than vim's own split default gives it for free.
/**
 * @brief Implements mep.vsplit_right(path): opens path in a new vertical split to the right of the focused pane.
 * @param L Lua state; arg 1 is the file path to open in the new pane.
 * @return Number of values pushed (0).
 */
int l_vsplit_right(lua_State *L) {
    const char *arg = luaL_checkstring(L, 1);
    editor_pane_split_right_path(lua_env_editor(L), arg);
    return 0;
}

/**
 * @brief Implements mep.pane_next_buffer(): switches the focused pane to its next buffer tab.
 * @param L Lua state.
 * @return Number of values pushed (0).
 */
int l_pane_next_buffer(lua_State *L) {
    editor_pane_next_buffer_tab(lua_env_editor(L));
    return 0;
}

/**
 * @brief Implements mep.pane_prev_buffer(): switches the focused pane to its previous buffer tab.
 * @param L Lua state.
 * @return Number of values pushed (0).
 */
int l_pane_prev_buffer(lua_State *L) {
    editor_pane_prev_buffer_tab(lua_env_editor(L));
    return 0;
}

/**
 * @brief Implements mep.pane_close_buffer(): closes the focused pane's current buffer tab.
 * @param L Lua state.
 * @return Number of values pushed (0).
 */
int l_pane_close_buffer(lua_State *L) {
    editor_pane_close_buffer_tab(lua_env_editor(L));
    return 0;
}

/**
 * @brief Implements mep.pane_move_buffer(dir): moves the focused pane's current buffer tab to a neighboring pane.
 * @param L Lua state; arg 1 is the direction string.
 * @return Number of values pushed (0).
 */
int l_pane_move_buffer(lua_State *L) {
    const char *arg = luaL_checkstring(L, 1);
    editor_pane_move_buffer_tab_to_neighbor(lua_env_editor(L), arg);
    return 0;
}

/**
 * @brief Implements mep.swap_pane(dir): swaps the focused pane with its neighbor in that direction, focus travelling with the pane that moved.
 * @param L Lua state; arg 1 is the direction string ("left"/"down"/"up"/"right").
 * @return Number of values pushed (0).
 */
int l_swap_pane(lua_State *L) {
    const char *arg = luaL_checkstring(L, 1);
    editor_pane_swap_direction(lua_env_editor(L), arg);
    return 0;
}

/**
 * @brief Implements mep.layout(kind): applies a named pane auto-layout.
 * @param L Lua state; arg 1 is the layout kind name.
 * @return Number of values pushed (0).
 */
int l_layout(lua_State *L) {
    const char *arg = luaL_checkstring(L, 1);
    editor_layout_apply(lua_env_editor(L), arg);
    return 0;
}

// mep.scratch() / mep.toggle_zen() (Phase 12).
int l_scratch(lua_State *L) {
    editor_open_scratch_buffer(lua_env_editor(L));
    return 0;
}

int l_toggle_zen(lua_State *L) {
    editor_zen_toggle(lua_env_editor(L));
    return 0;
}

/**
 * @brief Implements mep.menubar_toggle(): shows/hides the top menu bar, the same thing tapping mod1 does.
 * @param L Lua state.
 * @return Number of values pushed (0).
 */
int l_menubar_toggle(lua_State *L) {
    editor_menubar_toggle(lua_env_editor(L));
    return 0;
}

/**
 * @brief Implements mep.border_toggle(): hides the menu bar, tab bar and status line together if any is showing, otherwise shows all three.
 * @param L Lua state.
 * @return Number of values pushed (0).
 */
int l_border_toggle(lua_State *L) {
    editor_border_toggle(lua_env_editor(L));
    return 0;
}

/**
 * @brief Implements mep.tabbar_set_visible(on): shows or hides the tab bar outright.
 * @param L Lua state; arg 1 is whether the bar is shown.
 * @return Number of values pushed (0).
 */
int l_tabbar_set_visible(lua_State *L) {
    editor_tabbar_set_visible(lua_env_editor(L), lua_toboolean(L, 1) != 0);
    return 0;
}

/**
 * @brief Implements mep.tabbar_visible(): returns whether the tab bar is shown (zen mode aside).
 * @param L Lua state.
 * @return Number of values pushed (1: the visibility flag).
 */
int l_tabbar_visible(lua_State *L) {
    lua_pushboolean(L, editor_tabbar_visible(lua_env_editor(L)));
    return 1;
}

/**
 * @brief Implements mep.statusbar_set_visible(on): shows or hides the status line outright.
 * @param L Lua state; arg 1 is whether the line is shown.
 * @return Number of values pushed (0).
 */
int l_statusbar_set_visible(lua_State *L) {
    editor_statusbar_set_visible(lua_env_editor(L), lua_toboolean(L, 1) != 0);
    return 0;
}

/**
 * @brief Implements mep.statusbar_visible(): returns whether the status line is shown (zen mode aside).
 * @param L Lua state.
 * @return Number of values pushed (1: the visibility flag).
 */
int l_statusbar_visible(lua_State *L) {
    lua_pushboolean(L, editor_statusbar_visible(lua_env_editor(L)));
    return 1;
}

/**
 * @brief Implements mep.panebar_set_visible(on): shows or hides the header strip above every pane outright.
 * @param L Lua state; arg 1 is whether the headers are shown.
 * @return Number of values pushed (0).
 */
int l_panebar_set_visible(lua_State *L) {
    editor_panebar_set_visible(lua_env_editor(L), lua_toboolean(L, 1) != 0);
    return 0;
}

/**
 * @brief Implements mep.panebar_visible(): returns whether the per-pane header strips are shown.
 * @param L Lua state.
 * @return Number of values pushed (1: the visibility flag).
 */
int l_panebar_visible(lua_State *L) {
    lua_pushboolean(L, editor_panebar_visible(lua_env_editor(L)));
    return 1;
}

/**
 * @brief Implements mep.menubar_set_visible(on): shows or hides the top menu bar outright.
 * @param L Lua state; arg 1 is whether the bar is shown.
 * @return Number of values pushed (0).
 */
int l_menubar_set_visible(lua_State *L) {
    editor_menubar_set_visible(lua_env_editor(L), lua_toboolean(L, 1) != 0);
    return 0;
}

/**
 * @brief Implements mep.menubar_visible(): returns whether the top menu bar is currently shown.
 * @param L Lua state.
 * @return Number of values pushed (1: the visibility flag).
 */
int l_menubar_visible(lua_State *L) {
    lua_pushboolean(L, editor_menubar_visible(lua_env_editor(L)) ? 1 : 0);
    return 1;
}

/**
 * @brief Implements mep.menubar_tap_toggle_set(on): enables/disables the bare mod1 (Alt) tap that toggles the menu bar.
 * @param L Lua state; arg 1 is whether a bare mod1 tap toggles the menu bar.
 * @return Number of values pushed (0).
 */
int l_menubar_tap_toggle_set(lua_State *L) {
    editor_menubar_set_tap_toggle(lua_env_editor(L), lua_toboolean(L, 1) != 0);
    return 0;
}

/**
 * @brief Implements mep.menubar_tap_toggle_enabled(): returns whether a bare mod1 tap toggles the menu bar.
 * @param L Lua state.
 * @return Number of values pushed (1: the flag).
 */
int l_menubar_tap_toggle_enabled(lua_State *L) {
    lua_pushboolean(L, editor_menubar_tap_toggle_enabled(lua_env_editor(L)) ? 1 : 0);
    return 1;
}

// mep.set_statusline(fn): fn(), called each frame, returns an array of
// {text=, hl=} segments replacing the built-in status line (Phase 11).
int l_set_statusline(lua_State *L) {
    luaL_checktype(L, 1, LUA_TFUNCTION);
    lua_pushvalue(L, 1);
    int ref = luaL_ref(L, LUA_REGISTRYINDEX);
    editor_set_statusline_ref(lua_env_editor(L), ref);
    return 0;
}

// mep.set_winbar_click(fn): fn(dir_path), called when a directory segment of
// the per-pane header's path breadcrumb (mep's winbar equivalent) is
// clicked (Phase 11 click-dispatch gap). kBuiltinPickerSources wires this to
// mep.winbar_navigate by default.
int l_set_winbar_click(lua_State *L) {
    luaL_checktype(L, 1, LUA_TFUNCTION);
    lua_pushvalue(L, 1);
    int ref = luaL_ref(L, LUA_REGISTRYINDEX);
    editor_set_winbar_click_ref(lua_env_editor(L), ref);
    return 0;
}

// mep.resize_pane(direction, step?): moves the split boundary between the
// active pane and its neighbor "left"/"down"/"up"/"right" by `step` (a
// 0..1 fraction of the split's extent, defaults to 5% if omitted).
/**
 * @brief Implements mep.resize_pane(direction, step?): moves the split boundary between the active pane and its neighbor.
 * @param L Lua state; arg 1 is the direction ("left"/"down"/"up"/"right"), optional arg 2 the 0..1 step fraction (default 5%).
 * @return Number of values pushed (0).
 */
int l_resize_pane(lua_State *L) {
    const char *dir = luaL_checkstring(L, 1);
    float step = (float)luaL_optnumber(L, 2, 0.0);
    editor_pane_resize_active(lua_env_editor(L), dir, step);
    return 0;
}

// mep.pane_set_share(fraction): sets the active pane's share of its
// immediate parent split to an absolute 0..1 fraction, rather than nudging
// it by a step like mep.resize_pane -- only meaningful when that parent
// has exactly two children. Used by the built-in project_open to give the
// readme pane ~2/3 of the height and the terminal pane the rest.
/**
 * @brief Implements mep.pane_set_share(fraction): sets the active pane's share of its parent split to an absolute fraction.
 * @param L Lua state; arg 1 is the 0..1 share fraction.
 * @return Number of values pushed (0).
 */
int l_pane_set_share(lua_State *L) {
    float fraction = (float)luaL_checknumber(L, 1);
    editor_pane_set_active_share(lua_env_editor(L), fraction);
    return 0;
}

// mep.pane_focus(pane_id) -> bool: focuses that pane of the active tab
// (Editor::FocusPaneById, the same jump a header click makes); false, and
// a no-op, if no such pane exists in this tab any more.
/**
 * @brief Implements mep.pane_focus(pane_id): focuses a pane of the active tab by id.
 * @param L Lua state; arg 1 is the pane id.
 * @return Number of values pushed (1: true if the pane exists and is now focused).
 */
int l_pane_focus(lua_State *L) {
    int pane_id = (int)luaL_checkinteger(L, 1);
    lua_pushboolean(L, editor_pane_focus_by_id(lua_env_editor(L), pane_id));
    return 1;
}

// Argument 1 (a buffer id) or, when absent, the current buffer.
static int buffer_arg_or_current(lua_State *L, EditorState *ed) {
    return lua_isnoneornil(L, 1) ? editor_current_buffer_id(ed) : (int)luaL_checkinteger(L, 1);
}

// mep.pane_split_bottom(buffer_id?, share?): opens a new full-width pane
// along the bottom of the active tab (vim's `:botright split`, Editor::
// SplitTabBottom) showing buffer_id -- the current buffer when nil, the
// same way a bare `:split` duplicates it -- focused, taking `share`
// (default 0.3) of the tab's height. Unlike `:split`, the new pane spans
// the whole tab even when the focused pane sits inside a vsplit.
/**
 * @brief Implements mep.pane_split_bottom(buffer_id?, share?): opens and focuses a full-width bottom pane in the active tab.
 * @param L Lua state; optional arg 1 the buffer to show (default: the current buffer), optional arg 2 its height share (default 0.3).
 * @return Number of values pushed (0).
 */
int l_pane_split_bottom(lua_State *L) {
    EditorState *ed = lua_env_editor(L);
    int buffer_id = buffer_arg_or_current(L, ed);
    float share = (float)luaL_optnumber(L, 2, 0.3);
    editor_tab_split_bottom(ed, buffer_id, share);
    return 0;
}

// mep.pane_split_left(buffer_id?, share?): opens a new full-height pane
// along the left of the active tab (Editor::SplitTabLeft), the mirror
// image of mep.pane_split_bottom above -- same "the current buffer when
// nil" and "spans the whole tab even when the focused pane sits inside a
// split" behavior, just along the left edge instead of the bottom.
/**
 * @brief Implements mep.pane_split_left(buffer_id?, share?): opens and focuses a full-height left pane in the active tab.
 * @param L Lua state; optional arg 1 the buffer to show (default: the current buffer), optional arg 2 its width share (default 0.3).
 * @return Number of values pushed (0).
 */
int l_pane_split_left(lua_State *L) {
    EditorState *ed = lua_env_editor(L);
    int buffer_id = buffer_arg_or_current(L, ed);
    float share = (float)luaL_optnumber(L, 2, 0.3);
    editor_tab_split_left(ed, buffer_id, share);
    return 0;
}

// mep.pane_split_right(buffer_id?, share?): mep.pane_split_left's exact
// mirror image (Editor::SplitTabRight) -- same "the current buffer when
// nil" and "spans the whole tab even when the focused pane sits inside a
// split" behavior, just along the right edge instead of the left.
/**
 * @brief Implements mep.pane_split_right(buffer_id?, share?): opens and focuses a full-height right pane in the active tab.
 * @param L Lua state; optional arg 1 the buffer to show (default: the current buffer), optional arg 2 its width share (default 0.3).
 * @return Number of values pushed (0).
 */
int l_pane_split_right(lua_State *L) {
    EditorState *ed = lua_env_editor(L);
    int buffer_id = buffer_arg_or_current(L, ed);
    float share = (float)luaL_optnumber(L, 2, 0.3);
    editor_tab_split_right(ed, buffer_id, share);
    return 0;
}

// mep.split_below(path?): opens `path` (or duplicates the current buffer,
// like a bare `:split`, when omitted) in a new horizontal-split pane
// below the focused one -- the mirror image of mep.vsplit_right above,
// one axis over.
/**
 * @brief Implements mep.split_below(path?): opens a new horizontal split below the focused pane.
 * @param L Lua state; optional arg 1 the file path to open (default: duplicate the current buffer).
 * @return Number of values pushed (0).
 */
int l_split_below(lua_State *L) {
    const char *path = luaL_optstring(L, 1, "");
    editor_pane_split_below_path(lua_env_editor(L), path);
    return 0;
}

// mep.tab_new(buffer_id?): opens a new tab page showing an existing
// buffer (the current one when nil) -- `:tabnew` without a path would
// create a throwaway empty buffer first. The Buffers picker's C-t.
/**
 * @brief Implements mep.tab_new(buffer_id?): opens and focuses a new tab page showing an existing buffer.
 * @param L Lua state; optional arg 1 the buffer to show (default: the current buffer).
 * @return Number of values pushed (0).
 */
int l_tab_new(lua_State *L) {
    EditorState *ed = lua_env_editor(L);
    int buffer_id = buffer_arg_or_current(L, ed);
    editor_tab_new_with_buffer(ed, buffer_id);
    return 0;
}

/**
 * @brief Implements mep.pane_maximize_toggle(): maximizes the active pane, or restores the layout from before (Editor::TogglePaneMaximize).
 * @param L Lua state.
 * @return Number of values pushed (1: whether a pane is maximized afterwards).
 */
int l_pane_maximize_toggle(lua_State *L) {
    EditorState *ed = lua_env_editor(L);
    editor_pane_maximize_toggle(ed);
    lua_pushboolean(L, editor_pane_is_maximized(ed));
    return 1;
}

/**
 * @brief Implements mep.current_theme(): returns the name of the currently active color theme.
 * @param L Lua state.
 * @return Number of values pushed (1: the current theme name).
 */
int l_current_theme(lua_State *L) {
    lua_pushstring(L, editor_current_theme_name(lua_env_editor(L)));
    return 1;
}

// Per-pane buffer tabs + auto-layouts (Phase 14).
// mep.pane_open(path_or_buffer_id): a string opens (or reuses) that
// file's buffer; an integer adds that already-open buffer -- a terminal
// or unsaved one included, which have no path to reopen by (the Buffers
// picker's C-i).
/**
 * @brief Implements mep.pane_open(path_or_buffer_id): opens a file, or an existing buffer by id, as a buffer tab in the focused pane.
 * @param L Lua state; arg 1 is the file path, or an integer buffer id.
 * @return Number of values pushed (0).
 */
int l_pane_open(lua_State *L) {
    if (lua_isinteger(L, 1)) {
        editor_pane_open_buffer_id_in_tab(lua_env_editor(L), (int)lua_tointeger(L, 1));
        return 0;
    }
    const char *path = luaL_checkstring(L, 1);
    editor_pane_open_path_in_tab(lua_env_editor(L), path);
    return 0;
}

/**
 * @brief Implements mep.pane_reorder_buffer(delta): moves the focused pane's active buffer tab `delta` places along that pane's own tab strip (wrapping), leaving it the active tab.
 * @param L Lua state; arg 1 is the signed number of places (1 = one to the right).
 * @return Number of values pushed (0).
 */
int l_pane_reorder_buffer(lua_State *L) {
    editor_pane_reorder_buffer_tab(lua_env_editor(L), (int)luaL_checkinteger(L, 1));
    return 0;
}

/**
 * @brief Implements mep.tabbar_toggle(): shows/hides the tab bar at the top of the window.
 * @param L Lua state.
 * @return Number of values pushed (0).
 */
int l_tabbar_toggle(lua_State *L) {
    EditorState *ed = lua_env_editor(L);
    editor_tabbar_set_visible(ed, !editor_tabbar_visible(ed));
    return 0;
}

/**
 * @brief Implements mep.statusbar_toggle(): shows/hides the status line at the foot of the window.
 * @param L Lua state.
 * @return Number of values pushed (0).
 */
int l_statusbar_toggle(lua_State *L) {
    EditorState *ed = lua_env_editor(L);
    editor_statusbar_set_visible(ed, !editor_statusbar_visible(ed));
    return 0;
}

/**
 * @brief Implements mep.panebar_toggle(): shows/hides the header strip above every pane.
 * @param L Lua state.
 * @return Number of values pushed (0).
 */
int l_panebar_toggle(lua_State *L) {
    EditorState *ed = lua_env_editor(L);
    editor_panebar_set_visible(ed, !editor_panebar_visible(ed));
    return 0;
}
