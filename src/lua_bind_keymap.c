// mep.* bindings for key mappings (Normal/Visual, mod1, leader), running
// ex-commands, opening files and the system clipboard (the C++ editor
// through editor_bridge.h).

#include "lua_bind_keymap.h"

#include "base/str.h"
#include "editor_bridge.h"
#include "editor_normal.h"
#include "editor_state.h"
#include "lua_env.h"

#include "lauxlib.h"
#include "lua.h"

// mep.clipboard_get() -> text: the system clipboard's current text ("" if
// empty/unavailable -- see Editor::SystemClipboardRead for the wasm
// caveats). mep.clipboard_set(text): copies text to the system clipboard.
// Deliberately *not* routed through the unnamed register: these are the
// raw clipboard for scripts that want it (e.g. a "copy file path" command),
// and leave mep's own registers untouched.
/**
 * @brief Implements mep.clipboard_get(): returns the system clipboard's text.
 * @param L Lua state; no args.
 * @return Number of values pushed (1: the clipboard text, "" if none).
 */
int l_clipboard_get(lua_State *L) {
    Str text = STR_INIT;
    editor_clipboard_read(lua_env_editor(L), &text);
    lua_pushlstring(L, str_cstr(&text), text.len);
    str_free(&text);
    return 1;
}

/**
 * @brief Implements mep.clipboard_set(text): copies text to the system clipboard.
 * @param L Lua state; arg 1 is the text.
 * @return Number of values pushed (0).
 */
int l_clipboard_set(lua_State *L) {
    size_t len = 0;
    const char *s = luaL_checklstring(L, 1, &len);
    editor_clipboard_write(lua_env_editor(L), sv_make(s, len));
    return 0;
}

// mep.map(mode, key, fn, opts): binds a single key in normal ("n") or
// visual ("v"/"V") mode to a Lua function. Overrides the builtin for that
// key -- unless fn returns exactly `false`, which hands that keypress back
// to the builtin (a binding that only means something in some buffers,
// like mepml's `=`). `opts` is optional: {desc = "..."} records a human-readable
// description (Editor::AllMappingDescriptions()) for the help picker's
// keybinding introspection (NVIM_PARITY_PLAN.md Phase 25) -- mirrors
// mep.leader_map's own (positional, not opts-table) description arg;
// opts here since mep.map already has 3 positional args and more optional
// fields are plausible later, unlike leader_map's fixed shape.
/**
 * @brief Implements mep.map(mode, key, fn, opts): binds a key in Normal or Visual mode to a Lua function, optionally recording a description for the help picker.
 * @param L Lua state; arg 1 is the mode string ("n"/"v"/"V"), arg 2 the key, arg 3 the callback function, optional arg 4 a table with a "desc" field.
 * @return Number of values pushed (0).
 */
int l_map(lua_State *L) {
    const char *mode_str = luaL_checkstring(L, 1);
    const char *key = luaL_checkstring(L, 2);
    luaL_checktype(L, 3, LUA_TFUNCTION);
    lua_pushvalue(L, 3);
    int ref = luaL_ref(L, LUA_REGISTRYINDEX);
    // The description stays on the stack (anchored) until the call.
    const char *description = "";
    if (lua_gettop(L) >= 4 && lua_istable(L, 4)) {
        lua_getfield(L, 4, "desc");
        if (lua_isstring(L, -1)) description = lua_tostring(L, -1);
    }
    const bool visual = mode_str[0] == 'v' || mode_str[0] == 'V';
    editor_lua_map(lua_env_editor(L), visual, key, ref, description);
    return 0;
}

// mep.mapping_descriptions() -> array of {mode=, key=, desc=} for every
// mep.map() binding that was given an opts.desc -- what the help picker's
// keybinding introspection (NVIM_PARITY_PLAN.md Phase 25) reads to list
// "what does this key do" instead of just "what commands exist" (see
// kBuiltinDocs's mep.keymaps() picker in main.cpp, the consumer this
// registry was originally built for but went unconsumed until now).
/**
 * @brief Implements mep.mapping_descriptions(): lists every mep.map() binding that was given an opts.desc.
 * @param L Lua state.
 * @return Number of values pushed (1: array of {mode=, key=, desc=} tables).
 */
int l_mapping_descriptions(lua_State *L) {
    Str modes = STR_INIT;
    StrList keys = STRLIST_INIT, descs = STRLIST_INIT;
    editor_mapping_descriptions(lua_env_editor(L), &modes, &keys, &descs);
    lua_createtable(L, (int)keys.len, 0);
    for (size_t i = 0; i < keys.len; i++) {
        lua_createtable(L, 0, 3);
        lua_pushlstring(L, modes.ptr + i, 1);
        lua_setfield(L, -2, "mode");
        lua_pushlstring(L, str_cstr(&keys.items[i]), keys.items[i].len);
        lua_setfield(L, -2, "key");
        lua_pushlstring(L, str_cstr(&descs.items[i]), descs.items[i].len);
        lua_setfield(L, -2, "desc");
        lua_rawseti(L, -2, (lua_Integer)i + 1);
    }
    str_free(&modes);
    strlist_free(&keys);
    strlist_free(&descs);
    return 1;
}

// mep.leader_bindings() -> array of {seq=, desc=} for every mep.leader_map()
// registration, unfiltered by whichkey's own currently-typed prefix (unlike
// the transient WhichKey overlay, which only ever shows matches for
// whatever prefix is typed so far). The leader-sequence half of what
// mep.keymaps() (kBuiltinDocs, main.cpp) lists, alongside
// mep.mapping_descriptions()'s plain mep.map() side above.
/**
 * @brief Implements mep.leader_bindings(): lists every mep.leader_map() registration, unfiltered by any currently-typed prefix.
 * @param L Lua state.
 * @return Number of values pushed (1: array of {seq=, desc=} tables).
 */
int l_leader_bindings(lua_State *L) {
    StrList seqs = STRLIST_INIT, descs = STRLIST_INIT;
    editor_leader_bindings(lua_env_editor(L), &seqs, &descs);
    lua_createtable(L, (int)seqs.len, 0);
    for (size_t i = 0; i < seqs.len; i++) {
        lua_createtable(L, 0, 2);
        // Display form: Enter comes back as "<CR>", the same spelling
        // mep.leader_map accepted it in.
        lua_pushlstring(L, str_cstr(&seqs.items[i]), seqs.items[i].len);
        lua_setfield(L, -2, "seq");
        lua_pushlstring(L, str_cstr(&descs.items[i]), descs.items[i].len);
        lua_setfield(L, -2, "desc");
        lua_rawseti(L, -2, (lua_Integer)i + 1);
    }
    strlist_free(&seqs);
    strlist_free(&descs);
    return 1;
}

// mep.map_mod1(key, fn, repeat?, mode?): binds a single letter key under the mod1
// modifier (see mep.set_mod1), globally across all modes. `key` is a bare
// letter ("h") for mod1+letter, or "S-"/"C-" prefixed ("S-h", "C-h") for
// mod1+Shift+letter / mod1+Ctrl+letter. Two non-letter keys are also
// recognized, each its own special case in HandleMod1Shortcuts since
// neither falls in the A-Z scan the letter case uses: "Tab"/"S-Tab", and
// "CR"/"S-CR" (Enter -- no Ctrl variant, matching Tab). Overrides any
// prior mapping for that exact key, including the startup defaults.
//
// `repeat` (default false) lets holding the key keep re-firing it at the OS
// key-repeat rate instead of only on the initial press -- most mod1 actions
// (split, close buffer, popout toggle, ...) would misbehave if held (e.g.
// spawning a stack of splits, or flickering a toggle), so this defaults
// off; resize_pane's S-h/j/k/l bindings below are the one default case
// that opts in, matching how holding plain h/j/k/l already repeats in a
// buffer.
//
// `mode` (optional) of "n" restricts the binding to Normal mode: in any
// other mode the key passes through as if unbound (mod1+b's border toggle).
/**
 * @brief Implements mep.map_mod1(key, fn, repeat?, mode?): binds a single letter key (or "Tab"/"S-Tab"/"CR"/"S-CR") under the mod1 modifier, globally across all modes unless mode is "n".
 * @param L Lua state; arg 1 is the key, arg 2 the callback function, arg 3 (optional, default false) whether holding the key repeats it, arg 4 (optional) "n" to fire only in Normal mode.
 * @return Number of values pushed (0).
 */
int l_map_mod1(lua_State *L) {
    const char *key = luaL_checkstring(L, 1);
    luaL_checktype(L, 2, LUA_TFUNCTION);
    bool repeat = lua_toboolean(L, 3) != 0;
    const char *mode = luaL_optstring(L, 4, "");
    bool normal_only = mode[0] == 'n';
    lua_pushvalue(L, 2);
    int ref = luaL_ref(L, LUA_REGISTRYINDEX);
    editor_mod1_map(lua_env_editor(L), sv_from_cstr(key), ref, repeat, normal_only);
    return 0;
}

// mep.leader_map(sequence, description, fn[, icon[, icon_hl]]): binds a key
// sequence typed after the leader (e.g. mep.leader_map('ff', 'Find files',
// mep.find_files)). `icon` is an optional Nerd Font codepoint and `icon_hl`
// names its optional highlight group in the which-key popup.
int l_leader_map(lua_State *L) {
    const char *sequence = luaL_checkstring(L, 1);
    const char *description = luaL_checkstring(L, 2);
    luaL_checktype(L, 3, LUA_TFUNCTION);
    lua_pushvalue(L, 3);
    int ref = luaL_ref(L, LUA_REGISTRYINDEX);
    int icon = lua_isnoneornil(L, 4) ? 0 : (int)luaL_checkinteger(L, 4);
    const char *icon_hl = lua_isnoneornil(L, 5) ? "" : luaL_checkstring(L, 5);
    editor_register_which_key(lua_env_editor(L), sequence, description, ref, icon, icon_hl);
    return 0;
}

// mep.cmd(str): runs str as if typed after ":" and Enter pressed. General
// escape hatch for Lua to drive any ex-command (":vsplit", ":w", ...).
/**
 * @brief Implements mep.cmd(str): runs str as if typed after ":" and Enter were pressed.
 * @param L Lua state; arg 1 is the ex-command string.
 * @return Number of values pushed (0).
 */
int l_cmd(lua_State *L) {
    size_t len = 0;
    const char *s = luaL_checklstring(L, 1, &len);
    editor_command_run_sv(lua_env_editor(L), sv_make(s, len));
    return 0;
}

// mep.open(path): opens `path` in its default view -- for an .html/.htm
// file, that's the rendered :Browse viewer, not plain text (Editor::
// LoadFile's own force_text comment). Every picker/sidebar/LSP jump that
// just wants to "open this file" (file tree, find_files, buffers,
// live_grep, LSP goto/references, todos, git status, roam, leetcode)
// calls this instead of mep.cmd('e ' .. path), so the literal `:e`/
// `:edit` ex-command can stay the one deliberate force-text escape hatch
// without every other open path inheriting it too.
/**
 * @brief Implements mep.open(path): opens a file in its default view (e.g. the rendered viewer for HTML rather than plain text).
 * @param L Lua state; arg 1 is the path to open.
 * @return Number of values pushed (0).
 */
int l_open(lua_State *L) {
    size_t len = 0;
    const char *s = luaL_checklstring(L, 1, &len);
    editor_load_file_sv(lua_env_editor(L), sv_make(s, len));
    return 0;
}

// mep.pick_pane_open(path): like mep.open, but when the active tab has more
// than one candidate pane to host the file, first lets the user choose
// which window it opens in -- each candidate window gets a big centered
// letter (a, b, c ... in split order) and pressing it opens `path` there
// (main.cpp's pane picker, armed via Editor::RequestPanePick right after
// this frame's HandleInput). One candidate opens immediately with no
// prompt; none falls back to opening in the current pane. The file tree's
// Enter-on-a-file uses this so a file no longer always lands in one fixed
// default pane.
/**
 * @brief Implements mep.pick_pane_open(path): opens a file, prompting for the destination window when several exist.
 * @param L Lua state; arg 1 is the file path to open.
 * @return Number of values pushed (0).
 */
int l_pick_pane_open(lua_State *L) {
    size_t len = 0;
    const char *s = luaL_checklstring(L, 1, &len);
    editor_request_pane_pick(lua_env_editor(L), sv_make(s, len));
    return 0;
}

// mep.command_names() -> array of registered mep.command() names.
/**
 * @brief Implements mep.command_names(): lists the names of every command registered with mep.command().
 * @param L Lua state.
 * @return Number of values pushed (1: the array of command names).
 */
int l_command_names(lua_State *L) {
    StrList names = STRLIST_INIT;
    editor_lua_command_names(lua_env_editor(L), &names);
    lua_newtable(L);
    for (size_t i = 0; i < names.len; i++) {
        lua_pushstring(L, str_cstr(&names.items[i]));
        lua_rawseti(L, -2, (lua_Integer)i + 1);
    }
    strlist_free(&names);
    return 1;
}
