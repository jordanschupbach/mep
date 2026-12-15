// The core editing surface of mep.*: lines, cursor, modes, commands and
// key mappings (the C++ editor through editor_bridge.h).

#include "lua_bind_edit.h"

#include "editor_bridge.h"
#include "editor_state.h"
#include "lua_env.h"

#include "lauxlib.h"
#include "lua.h"

static void push_str(lua_State *L, Str *s) {
    lua_pushlstring(L, str_cstr(s), s->len);
    str_free(s);
}

// mep.get_line(row) -> string. `row` is 1-indexed, matching Lua/Vim
// convention; the editor's own indices are 0-based.
/**
 * @brief Implements mep.get_line(row): returns the text of a 1-indexed line.
 * @param L Lua state; arg 1 is the 1-indexed row number.
 * @return Number of values pushed (1: the line's text).
 */
int l_get_line(lua_State *L) {
    int row = (int)luaL_checkinteger(L, 1) - 1;
    Str text = STR_INIT;
    editor_lua_get_line(lua_env_editor(L), row, &text);
    push_str(L, &text);
    return 1;
}

/**
 * @brief Implements mep.set_line(row, text): replaces the content of a 1-indexed line.
 * @param L Lua state; arg 1 is the 1-indexed row number, arg 2 is the replacement text.
 * @return Number of values pushed (0).
 */
int l_set_line(lua_State *L) {
    int row = (int)luaL_checkinteger(L, 1) - 1;
    size_t len = 0;
    const char *s = luaL_checklstring(L, 2, &len);
    editor_lua_set_line(lua_env_editor(L), row, sv_make(s, len));
    return 0;
}

/**
 * @brief Implements mep.line_count(): returns the number of lines in the current buffer.
 * @param L Lua state.
 * @return Number of values pushed (1: the line count).
 */
int l_line_count(lua_State *L) {
    lua_pushinteger(L, editor_buffer_line_count(lua_env_editor(L)));
    return 1;
}

// mep.visual_selection() -> string ("" if no Visual selection is active).
// Charwise/linewise selections join lines with '\n'; a Visual Block
// selection returns one row's slice per line, also '\n'-joined, matching
// how a blockwise register's own text looks (see Editor::YankRange).
// Read-only: unlike y/d in Visual mode, this writes no register and
// leaves the selection itself untouched, so it's safe to call just to
// *look* at what's selected (e.g. before sending it to a REPL/AI chat).
/**
 * @brief Implements mep.visual_selection(): returns the currently selected text without altering the selection or any register.
 * @param L Lua state.
 * @return Number of values pushed (1: the selection's text, "" if none).
 */
int l_visual_selection(lua_State *L) {
    Str text = STR_INIT;
    editor_lua_visual_selection(lua_env_editor(L), &text);
    push_str(L, &text);
    return 1;
}

// mep.cursor() -> row, col (both 1-indexed).
/**
 * @brief Implements mep.cursor(): returns the current cursor position.
 * @param L Lua state.
 * @return Number of values pushed (2: 1-indexed row and column).
 */
int l_cursor(lua_State *L) {
    int row = 0, col = 0;
    editor_lua_cursor(lua_env_editor(L), &row, &col);
    lua_pushinteger(L, row + 1);
    lua_pushinteger(L, col + 1);
    return 2;
}

/**
 * @brief Implements mep.set_cursor(row, col): moves the cursor to a 1-indexed position.
 * @param L Lua state; arg 1 is the 1-indexed row, arg 2 the 1-indexed column.
 * @return Number of values pushed (0).
 */
int l_set_cursor(lua_State *L) {
    int row = (int)luaL_checkinteger(L, 1) - 1;
    int col = (int)luaL_checkinteger(L, 2) - 1;
    editor_lua_set_cursor(lua_env_editor(L), row, col);
    return 0;
}

// mep.current_buffer() -> the active pane's own buffer id.
/**
 * @brief Implements mep.current_buffer(): returns the active pane's buffer id.
 * @param L Lua state.
 * @return Number of values pushed (1: the current buffer id).
 */
int l_current_buffer(lua_State *L) {
    lua_pushinteger(L, editor_current_buffer_id(lua_env_editor(L)));
    return 1;
}

// mep.visual_change(): the Lua equivalent of pressing "c" on the current
// Visual selection -- deletes it (with the same undo/register semantics
// as any other change) and leaves the cursor, in Insert mode, at the
// deletion point, ready for mep.insert_text to stream a replacement in.
/**
 * @brief Implements mep.visual_change(): deletes the current Visual selection and enters Insert mode at the deletion point, like pressing "c".
 * @param L Lua state.
 * @return Number of values pushed (0).
 */
int l_visual_change(lua_State *L) {
    editor_lua_visual_change(lua_env_editor(L));
    return 0;
}

// mep.enter_normal(): the Lua equivalent of pressing <Esc> -- returns to
// Normal mode from Insert or Visual.
/**
 * @brief Implements mep.enter_normal(): returns to Normal mode from Insert or Visual, like pressing Escape.
 * @param L Lua state.
 * @return Number of values pushed (0).
 */
int l_enter_normal(lua_State *L) {
    editor_lua_enter_normal(lua_env_editor(L));
    return 0;
}

// mep.enter_insert(): the Lua equivalent of pressing "i" -- pushes one
// undo checkpoint and enters Insert mode. Used by speech-to-text so a
// streamed-in transcript behaves like typed text (one undo step per
// dictation) when the buffer wasn't already in Insert mode.
/**
 * @brief Implements mep.enter_insert(): pushes an undo checkpoint and enters Insert mode, like pressing "i".
 * @param L Lua state.
 * @return Number of values pushed (0).
 */
int l_enter_insert(lua_State *L) {
    editor_lua_enter_insert(lua_env_editor(L));
    return 0;
}

// mep.is_insert_mode() -> true while Mode::Insert is active.
/**
 * @brief Implements mep.is_insert_mode(): reports whether Insert mode is currently active.
 * @param L Lua state.
 * @return Number of values pushed (1: true if in Insert mode).
 */
int l_is_insert_mode(lua_State *L) {
    lua_pushboolean(L, editor_lua_is_insert_mode(lua_env_editor(L)));
    return 1;
}

/**
 * @brief Implements mep.quit(): requests that the editor exit.
 * @param L Lua state.
 * @return Number of values pushed (0).
 */
int l_quit(lua_State *L) {
    lua_env_editor(L)->should_quit_ = true;
    return 0;
}

// The (name-or-key, function) argument pair every registration takes.
static int check_key_and_function(lua_State *L, const char **key) {
    *key = luaL_checkstring(L, 1);
    luaL_checktype(L, 2, LUA_TFUNCTION);
    lua_pushvalue(L, 2);
    return luaL_ref(L, LUA_REGISTRYINDEX);
}

// mep.command(name, fn): defines a ":name" ex-command implemented in Lua.
/**
 * @brief Implements mep.command(name, fn): registers a Lua function as a ":name" ex-command.
 * @param L Lua state; arg 1 is the command name, arg 2 the callback function.
 * @return Number of values pushed (0).
 */
int l_command(lua_State *L) {
    const char *name;
    int ref = check_key_and_function(L, &name);
    editor_register_lua_command(lua_env_editor(L), name, ref);
    return 0;
}

// mep.map_g(key, fn): binds a single letter key after a leading "g" in
// Normal mode (e.g. "d" for "gd") to a Lua callback -- for g-prefixed
// actions mep's own built-in motions don't already claim (gg/ge/gE/gu/
// gU/gJ/gv). A bare mep.map only ever sees a single already-unprefixed
// keystroke, so it can't reach anything typed after a pending "g" the
// way this can. Fires as a freestanding action, never composed with a
// pending operator (see Editor::DispatchNormalKey's own comment on why:
// unlike gg/ge/gE, a Lua-side g-action -- e.g. an LSP goto-definition --
// can't resolve a target position synchronously for ApplyOperator).
/**
 * @brief Implements mep.map_g(key, fn): binds a Lua callback to a key following a leading "g" in Normal mode.
 * @param L Lua state; arg 1 is the key following "g", arg 2 the callback function.
 * @return Number of values pushed (0).
 */
int l_map_g(lua_State *L) {
    const char *key;
    int ref = check_key_and_function(L, &key);
    editor_register_g_mapping(lua_env_editor(L), key, ref);
    return 0;
}

// mep.map_g_visual(key, fn): same as mep.map_g, but for Visual mode's own
// separate g-prefix dispatch (DispatchVisualKey) instead of Normal's --
// the two never share a table, so e.g. "gl" can mean something different
// (or nothing) in Visual mode than it does in Normal mode.
/**
 * @brief Implements mep.map_g_visual(key, fn): binds a Lua callback to a key following a leading "g" in Visual mode.
 * @param L Lua state; arg 1 is the key following "g", arg 2 the callback function.
 * @return Number of values pushed (0).
 */
int l_map_g_visual(lua_State *L) {
    const char *key;
    int ref = check_key_and_function(L, &key);
    editor_register_visual_g_mapping(lua_env_editor(L), key, ref);
    return 0;
}

// mep.map_bracket_prev(key, fn) / mep.map_bracket_next(key, fn): same
// shape as mep.map_g, but for a leading "[" / "]" instead of "g" (e.g.
// "e" for "[e"/"]e" LSP diagnostic navigation) -- mep has no built-in
// bracket motion of its own beyond the unrelated i[/a[ text objects, so
// there's nothing these could collide with.
/**
 * @brief Implements mep.map_bracket_prev(key, fn): binds a Lua callback to a key following a leading "[" in Normal mode.
 * @param L Lua state; arg 1 is the key following "[", arg 2 the callback function.
 * @return Number of values pushed (0).
 */
int l_map_bracket_prev(lua_State *L) {
    const char *key;
    int ref = check_key_and_function(L, &key);
    editor_register_bracket_prev_mapping(lua_env_editor(L), key, ref);
    return 0;
}

/**
 * @brief Implements mep.map_bracket_next(key, fn): binds a Lua callback to a key following a leading "]" in Normal mode.
 * @param L Lua state; arg 1 is the key following "]", arg 2 the callback function.
 * @return Number of values pushed (0).
 */
int l_map_bracket_next(lua_State *L) {
    const char *key;
    int ref = check_key_and_function(L, &key);
    editor_register_bracket_next_mapping(lua_env_editor(L), key, ref);
    return 0;
}

// mep.set_mod1(name): "alt" (default), "ctrl", "shift", or "super".
/**
 * @brief Implements mep.set_mod1(name): selects which physical modifier key acts as "mod1" for mep.map_mod1 bindings.
 * @param L Lua state; arg 1 is the modifier name ("alt", "ctrl", "shift", or "super").
 * @return Number of values pushed (0).
 */
int l_set_mod1(lua_State *L) {
    const char *name = luaL_checkstring(L, 1);
    editor_set_mod1(lua_env_editor(L), name);
    return 0;
}

// mep.mod1_name() -> "Alt"/"Ctrl"/"Shift"/"Super", whichever mep.set_mod1
// last selected. For anything that has to *name* the modifier in text the
// user reads (the keymaps picker's bare-mod1-tap row) rather than act on
// it -- hardcoding "Alt" there would lie to anyone who rebound it.
/**
 * @brief Implements mep.mod1_name(): returns the display name of whichever modifier is currently mod1.
 * @param L Lua state.
 * @return Number of values pushed (1: the modifier's name).
 */
int l_mod1_name(lua_State *L) {
    Str name = STR_INIT;
    editor_mod1_name(lua_env_editor(L), &name);
    lua_pushstring(L, str_cstr(&name));
    str_free(&name);
    return 1;
}

// mep.insert_typed_count() -> integer: printable keys typed in Insert mode
// so far. The autosnippet poller watches it, since a keystroke that
// replaced a selected placeholder shrinks the line instead of growing it.
/**
 * @brief Implements mep.insert_typed_count(): the Insert-mode typed-character counter.
 * @param L Lua state.
 * @return Number of values pushed (1: integer).
 */
int l_insert_typed_count(lua_State *L) {
    lua_pushinteger(L, (lua_Integer)lua_env_editor(L)->insert_typed_count_);
    return 1;
}

/**
 * @brief Implements mep.can_insert_text(): checks whether the current buffer has an editable text cursor.
 */
int l_can_insert_text(lua_State *L) {
    lua_pushboolean(L, editor_can_insert_at_text_cursor(lua_env_editor(L)));
    return 1;
}

// mep.set_leader(key): single-char string, the whichkey trigger (Phase 11).
int l_set_leader(lua_State *L) {
    const char *key = luaL_checkstring(L, 1);
    if (key[0] != '\0') lua_env_editor(L)->leader_key_ = key[0];
    return 0;
}

// mep.leader_group(prefix, label[, icon[, icon_hl]]): names a group of leader.map bindings
// sharing `prefix` (e.g. mep.leader_group('o', 'org')) so the whichkey
// popup shows one collapsed, optionally icon-decorated row instead of every
// leaf under it. `icon`, when supplied, is a Nerd Font codepoint; `icon_hl`
// optionally names the highlight group used to color it.
int l_leader_group(lua_State *L) {
    const char *prefix = luaL_checkstring(L, 1);
    const char *label = luaL_checkstring(L, 2);
    int icon = lua_isnoneornil(L, 3) ? 0 : (int)luaL_checkinteger(L, 3);
    const char *icon_hl = lua_isnoneornil(L, 4) ? "" : luaL_checkstring(L, 4);
    editor_register_which_key_group(lua_env_editor(L), prefix, label, icon, icon_hl);
    return 0;
}
