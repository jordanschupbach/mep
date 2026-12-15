// mep.buffer_* and friends: buffers, their per-buffer hooks and flags,
// decoration namespaces and the edit/save epochs (the C++ editor through
// editor_bridge.h).

#include "lua_bind_buffer.h"

#include "editor_bridge.h"
#include "editor_state.h"
#include "lua_env.h"

#include "lauxlib.h"
#include "lua.h"

/**
 * @brief Implements mep.buffer_on_screen(buffer_id): whether some pane in the active tab shows the buffer.
 * @param L Lua state; arg 1 is the buffer id.
 * @return Number of values pushed (1, a boolean).
 */
int l_buffer_on_screen(lua_State *L) {
    int id = (int)luaL_checkinteger(L, 1);
    lua_pushboolean(L, editor_buffer_on_screen(lua_env_editor(L), id));
    return 1;
}

// mep.buffer_set_on_enter(buffer_id, fn): fn() replaces whatever bare
// Enter/KP_Enter already does in Normal mode (nothing, by default -- see
// SetBufferOnEnter's own comment, editor.h) while `buffer_id` is the
// active pane's buffer. One callback per buffer; re-registering replaces it.
/**
 * @brief Implements mep.buffer_set_on_enter(buffer_id, fn): registers a callback that replaces bare Enter/KP_Enter's default Normal-mode behavior for a buffer.
 * @param L Lua state; arg 1 is the buffer id, arg 2 the callback function.
 * @return Number of values pushed (0).
 */
int l_buffer_set_on_enter(lua_State *L) {
    int buffer_id = (int)luaL_checkinteger(L, 1);
    luaL_checktype(L, 2, LUA_TFUNCTION);
    lua_pushvalue(L, 2);
    int ref = luaL_ref(L, LUA_REGISTRYINDEX);
    editor_buffer_set_on_enter(lua_env_editor(L), buffer_id, ref);
    return 0;
}

// mep.buffer_set_on_write(buffer_id, fn): fn() replaces `:w`/`:wq`/`ZZ`'s
// real disk write for `buffer_id`. Returning false rejects the write.
// See Editor::SetBufferOnWrite (editor.h).
/**
 * @brief Implements mep.buffer_set_on_write(buffer_id, fn): registers a callback that replaces a buffer's real disk write.
 * @param L Lua state; arg 1 is the buffer id, arg 2 the callback function.
 * @return Number of values pushed (0).
 */
int l_buffer_set_on_write(lua_State *L) {
    int buffer_id = (int)luaL_checkinteger(L, 1);
    luaL_checktype(L, 2, LUA_TFUNCTION);
    lua_pushvalue(L, 2);
    int ref = luaL_ref(L, LUA_REGISTRYINDEX);
    editor_buffer_set_on_write(lua_env_editor(L), buffer_id, ref);
    return 0;
}

// mep.buffer_set_on_image_toggle(buffer_id, fn): fn() replaces the builtin
// Shift+I (insert at first non-blank) for `buffer_id` (Editor::
// SetBufferOnImageToggle's own comment, editor.h) while it's the active
// pane's buffer. One callback per buffer; re-registering replaces it.
/**
 * @brief Implements mep.buffer_set_on_image_toggle(buffer_id, fn): registers a callback that
 * replaces bare Shift+I's default Normal-mode behavior for a buffer.
 * @param L Lua state; arg 1 is the buffer id, arg 2 the callback function.
 * @return Number of values pushed (0).
 */
int l_buffer_set_on_image_toggle(lua_State *L) {
    int buffer_id = (int)luaL_checkinteger(L, 1);
    luaL_checktype(L, 2, LUA_TFUNCTION);
    lua_pushvalue(L, 2);
    int ref = luaL_ref(L, LUA_REGISTRYINDEX);
    editor_buffer_set_on_image_toggle(lua_env_editor(L), buffer_id, ref);
    return 0;
}

/**
 * @brief Implements mep.buffer_set_hide_line_numbers(id, hide): opts a buffer out of the number/relativenumber gutter.
 * @param L Lua state; arg 1 is the buffer id, arg 2 whether to hide line numbers.
 * @return Number of values pushed (0).
 */
int l_buffer_set_hide_line_numbers(lua_State *L) {
    int id = (int)luaL_checkinteger(L, 1);
    bool on = lua_toboolean(L, 2) != 0;
    editor_buffer_set_hide_line_numbers(lua_env_editor(L), id, on);
    return 0;
}

/**
 * @brief Implements mep.buffer_set_row_cursor(id, on): makes a buffer's cursor select a whole row instead of a character.
 * @param L Lua state; arg 1 is the buffer id, arg 2 whether the row-cursor rendering is on.
 * @return Number of values pushed (0).
 */
int l_buffer_set_row_cursor(lua_State *L) {
    int id = (int)luaL_checkinteger(L, 1);
    bool on = lua_toboolean(L, 2) != 0;
    editor_buffer_set_row_cursor(lua_env_editor(L), id, on);
    return 0;
}

/**
 * @brief Implements mep.buffer_set_unlisted(id, on): hides a buffer from the Buffers sidebar and the buffer picker.
 * @param L Lua state; arg 1 is the buffer id, arg 2 whether the buffer is hidden from those lists.
 * @return Number of values pushed (0).
 */
int l_buffer_set_unlisted(lua_State *L) {
    int id = (int)luaL_checkinteger(L, 1);
    bool on = lua_toboolean(L, 2) != 0;
    editor_buffer_set_unlisted(lua_env_editor(L), id, on);
    return 0;
}

// mep.buffer_delete(id, force?): drops buffer `id` (:bdelete's
// Editor::BufferDeleteById -- panes showing it fall back to another
// buffer). `force` (default false) discards unsaved changes. Used by the
// git panel to drop the COMMIT_EDITMSG buffer once its float has closed.
/**
 * @brief Implements mep.buffer_delete(id, force?): deletes a buffer by id.
 * @param L Lua state; arg 1 buffer id, optional arg 2 force (discard unsaved changes).
 * @return Number of values pushed (0).
 */
int l_buffer_delete(lua_State *L) {
    int id = (int)luaL_checkinteger(L, 1);
    bool on = lua_toboolean(L, 2) != 0;
    editor_buffer_delete_for_lua(lua_env_editor(L), id, on);
    return 0;
}

/**
 * @brief Implements mep.buffer_modified(id): returns whether a buffer has unsaved changes.
 * @param L Lua state; arg 1 is the buffer id.
 * @return Number of values pushed (1: true if modified).
 */
int l_buffer_modified(lua_State *L) {
    int id = (int)luaL_checkinteger(L, 1);
    lua_pushboolean(L, editor_buffer_modified_for_lua(lua_env_editor(L), id));
    return 1;
}

/**
 * @brief Implements mep.buffer_switch(id): switches the focused pane to show a given buffer.
 * @param L Lua state; arg 1 is the buffer id.
 * @return Number of values pushed (0).
 */
int l_buffer_switch(lua_State *L) {
    int id = (int)luaL_checkinteger(L, 1);
    editor_buffer_switch_for_lua(lua_env_editor(L), id);
    return 0;
}

// mep.pane_focus_buffer(id) -> bool (true if some pane in the active tab
// already shows buffer id, now focused; false, no-op, otherwise).
/**
 * @brief Implements mep.pane_focus_buffer(id): focuses whichever pane in the active tab already shows a given buffer.
 * @param L Lua state; arg 1 is the buffer id.
 * @return Number of values pushed (1: true if a pane was found and focused, false otherwise).
 */
int l_pane_focus_buffer(lua_State *L) {
    int id = (int)luaL_checkinteger(L, 1);
    lua_pushboolean(L, editor_pane_focus_showing_buffer(lua_env_editor(L), id));
    return 1;
}

// mep.jump_to_buffer(id) -> bool: mep.pane_focus_buffer's cross-workspace,
// cross-tab big sibling (Editor::JumpToBuffer) -- switches to the buffer's
// workspace, then the tab and pane holding it (activating a hidden buffer
// tab if that's where it is), showing it in the current pane as a last
// resort. False only for an invalid id / an unswitchable workspace.
/**
 * @brief Implements mep.jump_to_buffer(id): switches workspace/tab/pane to land on a buffer wherever it lives.
 * @param L Lua state; arg 1 is the buffer id.
 * @return Number of values pushed (1: boolean success).
 */
int l_jump_to_buffer(lua_State *L) {
    int id = (int)luaL_checkinteger(L, 1);
    lua_pushboolean(L, editor_jump_to_buffer(lua_env_editor(L), id));
    return 1;
}

// mep.buffer_workspace(id) -> workspace id owning the buffer, or nil for an
// unscoped buffer (-1: dashboard/scratch) or an invalid id. Pair with
// mep.workspace_list() for the name.
/**
 * @brief Implements mep.buffer_workspace(id): the stable id of the workspace a buffer belongs to.
 * @param L Lua state; arg 1 is the buffer id.
 * @return Number of values pushed (1: integer workspace id, or nil).
 */
/**
 * @brief Implements mep.buffer_valid(id): whether a buffer id still names an open (not deleted) buffer.
 * @param L Lua state; arg 1 is the buffer id.
 * @return Number of values pushed (1: boolean).
 */
int l_buffer_valid(lua_State *L) {
    int id = (int)luaL_checkinteger(L, 1);
    lua_pushboolean(L, editor_buffer_is_live(lua_env_editor(L), id));
    return 1;
}

// mep.buffer_save(id [, force]) -> bool: writes buffer `id` to its own
// filename. false (with an E32/E141/E13 status) on an unnamed buffer, a
// write error, or a file that changed on disk under the buffer. `force`
// overrides only that last case (SaveBuffer's staleness guard) -- the quit
// popup passes it after telling the user the file changed and being told to
// overwrite anyway.
int l_buffer_save(lua_State *L) {
    int id = (int)luaL_checkinteger(L, 1);
    const bool force = lua_toboolean(L, 2) != 0;
    lua_pushboolean(L, editor_buffer_save_by_id(lua_env_editor(L), id, force) ? 1 : 0);
    return 1;
}

// mep.buffer_changed_on_disk(id) -> bool: whether `id`'s file was rewritten
// under it since it was read or last written (a `git pull`, a rebase,
// another editor). False whenever that can't be known -- see
// Editor::BufferChangedOnDisk.
int l_buffer_changed_on_disk(lua_State *L) {
    int id = (int)luaL_checkinteger(L, 1);
    lua_pushboolean(L, editor_buffer_changed_on_disk(lua_env_editor(L), id) ? 1 : 0);
    return 1;
}

// mep.buffer_reload(id [, force]) -> bool: re-reads `id`'s file from disk in
// place, keeping each pane's clamped cursor and the buffer's folds/marks.
// Without `force` a buffer with unsaved edits is left alone (false); with it
// the edits go to the undo stack, so `u` brings them back.
int l_buffer_reload(lua_State *L) {
    int id = (int)luaL_checkinteger(L, 1);
    const bool force = lua_toboolean(L, 2) != 0;
    lua_pushboolean(L, editor_buffer_reload_from_disk(lua_env_editor(L), id, force) ? 1 : 0);
    return 1;
}

// mep.buffer_set_drag_resolver(buffer_id, fn): registers `fn(row) -> path
// or nil` as this buffer's "drag a row out onto a pane" hook (see
// Editor::SetBufferDragResolver's own comment, editor.h) -- e.g. the file
// tree buffer's row-to-path parser, or the Buffers sidebar's row-to-
// filename lookup, restoring/extending the drag-and-drop-to-open gesture
// for buffers that aren't a docked SidebarInstance (which gets it for
// free from g_sidebar_row_rects/SidebarLineWidgetId already). Pass fn as
// nil/false to unregister.
/**
 * @brief Implements mep.buffer_set_drag_resolver(buffer_id, fn): registers a row->path resolver so a buffer's own rows can be dragged onto a pane to open.
 * @param L Lua state; arg 1 buffer id, arg 2 the resolver function (or nil/false to unregister).
 * @return Number of values pushed (0).
 */
int l_buffer_set_drag_resolver(lua_State *L) {
    int id = (int)luaL_checkinteger(L, 1);
    int ref = 0;
    if (lua_isfunction(L, 2)) {
        lua_pushvalue(L, 2);
        ref = luaL_ref(L, LUA_REGISTRYINDEX);
    }
    editor_buffer_set_drag_resolver(lua_env_editor(L), id, ref);
    return 0;
}

// mep.ns_create(name) -> id. Stable per name (nvim_create_namespace-like).
/**
 * @brief Implements mep.ns_create(name): looks up (or creates) a stable decoration namespace id for a given name.
 * @param L Lua state; arg 1 is the namespace name.
 * @return Number of values pushed (1: the namespace id).
 */
int l_ns_create(lua_State *L) {
    const char *name = luaL_checkstring(L, 1);
    lua_pushinteger(L, editor_namespace_create(lua_env_editor(L), name));
    return 1;
}

/**
 * @brief Implements mep.ns_clear(ns): removes every decoration previously added under a namespace id.
 * @param L Lua state; arg 1 is the namespace id.
 * @return Number of values pushed (0).
 */
int l_ns_clear(lua_State *L) {
    int ns = (int)luaL_checkinteger(L, 1);
    editor_namespace_clear(lua_env_editor(L), ns);
    return 0;
}

/**
 * @brief Implements mep.buffer_ns_clear(buffer_id, ns): clears every decoration under a namespace in a specific (possibly background) buffer.
 * @param L Lua state; arg 1 is the buffer id, arg 2 the namespace id.
 * @return Number of values pushed (0).
 */
int l_buffer_ns_clear(lua_State *L) {
    int buffer_id = (int)luaL_checkinteger(L, 1);
    int ns = (int)luaL_checkinteger(L, 2);
    editor_namespace_clear_in_buffer(lua_env_editor(L), buffer_id, ns);
    return 0;
}

// mep.buffer_new() -> buffer id, an empty buffer *not* switched to (Part
// VI Phase 27: a dedicated Run/REPL output buffer, created before the
// caller `:split`s a pane and `mep.buffer_switch`es it into view there).
/**
 * @brief Implements mep.buffer_new(): creates a new empty buffer without switching any pane to it.
 * @param L Lua state.
 * @return Number of values pushed (1: the new buffer's id).
 */
int l_buffer_new(lua_State *L) {
    lua_pushinteger(L, editor_buffer_create_for_lua(lua_env_editor(L)));
    return 1;
}

/**
 * @brief Implements mep.buffer_set_filename(id, name): sets a buffer's raw filename.
 * @param L Lua state; arg 1 is the buffer id, arg 2 the new filename.
 * @return Number of values pushed (0).
 */
int l_buffer_set_filename(lua_State *L) {
    int id = (int)luaL_checkinteger(L, 1);
    const char *name = luaL_checkstring(L, 2);
    editor_buffer_set_filename_for_lua(lua_env_editor(L), id, name);
    return 0;
}

/**
 * @brief Implements mep.buffer_set_footer(id, text, hl?): sets the key hint drawn along the bottom of panes showing a buffer.
 * @param L Lua state; arg 1 is the buffer id, arg 2 the hint text (nil/"" removes it), arg 3 an optional highlight group.
 * @return Number of values pushed (0).
 */
int l_buffer_set_footer(lua_State *L) {
    int id = (int)luaL_checkinteger(L, 1);
    const char *text = luaL_optstring(L, 2, "");
    const char *hl = luaL_optstring(L, 3, "");
    editor_buffer_set_footer(lua_env_editor(L), id, text, hl);
    return 0;
}

/**
 * @brief Implements mep.buffer_set_wrap(id, wrap): opts a buffer out of :set wrap's soft-wrap.
 * @param L Lua state; arg 1 is the buffer id, arg 2 whether soft-wrap stays enabled for it.
 * @return Number of values pushed (0).
 */
int l_buffer_set_wrap(lua_State *L) {
    int id = (int)luaL_checkinteger(L, 1);
    bool wrap = lua_toboolean(L, 2) != 0;
    editor_buffer_set_no_wrap(lua_env_editor(L), id, !wrap);
    return 0;
}

// mep.buffer_open_beside(id, direction?) -> pane id: shows buffer `id`
// in the focused pane when that's an ordinary document pane -- plain
// mep.buffer_switch -- but in the nearest non-navigator pane in
// `direction` ('right' by default, else 'left'/'up'/'down') when the
// focused pane is itself a list you pick things from: the Buffers
// sidebar opened as a pane, the file tree, git status. Splits that way
// when there's no such neighbor. This is what keeps the Buffers
// sidebar's own rows from opening *over* the sidebar you clicked in.
/**
 * @brief Implements mep.buffer_open_beside(id, direction?): shows a buffer in a pane that isn't a navigator, splitting if need be.
 * @param L Lua state; arg 1 is the buffer id, optional arg 2 the direction to look in (default "right").
 * @return Number of values pushed (1: the pane id it landed in, or -1).
 */
int l_buffer_open_beside(lua_State *L) {
    int id = (int)luaL_checkinteger(L, 1);
    const char *dir = luaL_optstring(L, 2, "right");
    lua_pushinteger(L, editor_buffer_open_beside(lua_env_editor(L), id, dir));
    return 1;
}

// mep.buffer_filename(id) -> raw path, '' for a terminal/unsaved buffer.
/**
 * @brief Implements mep.buffer_filename(id): returns a buffer's file path.
 * @param L Lua state; arg 1 is the buffer id.
 * @return Number of values pushed (1: the path, or "" for a terminal/unsaved buffer).
 */
int l_buffer_filename(lua_State *L) {
    int id = (int)luaL_checkinteger(L, 1);
    Str name = STR_INIT;
    editor_buffer_filename_for_lua(lua_env_editor(L), id, &name);
    lua_pushstring(L, str_cstr(&name));
    str_free(&name);
    return 1;
}

// mep.buffer_count() -> number of open buffers (cheap poll target, unlike
// mep.buffer_list() which allocates a full label table every call).
/**
 * @brief Implements mep.buffer_count(): returns the number of currently open buffers.
 * @param L Lua state.
 * @return Number of values pushed (1: the buffer count).
 */
int l_buffer_count(lua_State *L) {
    lua_pushinteger(L, editor_buffer_count_for_lua(lua_env_editor(L)));
    return 1;
}

// mep.reveal_buffer(id[, to_top]) -> bool: mep.jump_to_buffer's
// "show it, don't go there" sibling (Editor::RevealBuffer) -- brings the
// buffer to the front of whichever pane in the active tab holds it, hidden
// buffer tabs included, and leaves focus/cursor/mode exactly where they
// were. False when no pane in the active tab holds it (no current-pane
// fallback, unlike jump_to_buffer). to_top also parks that pane's own
// cursor on line 1, for a buffer whose text was just wholly replaced.
/**
 * @brief Implements mep.reveal_buffer(id[, to_top]): brings a buffer to the front of its own pane without moving focus.
 * @param L Lua state; arg 1 is the buffer id, optional arg 2 resets that pane's cursor to the first line.
 * @return Number of values pushed (1: true if a pane in the active tab holds that buffer).
 */
int l_reveal_buffer(lua_State *L) {
    int id = (int)luaL_checkinteger(L, 1);
    bool to_top = lua_toboolean(L, 2) != 0;
    lua_pushboolean(L, editor_reveal_buffer(lua_env_editor(L), id, to_top));
    return 1;
}

// mep.buffer_text_cols(id) -> how many text columns the pane (in the active
// tab) showing `id` draws, or nil if no pane shows it / it was never drawn
// -- see Pane::text_cols. Lets a Lua-rendered buffer (kBuiltinLanguageUiR's
// Help tab) hard-wrap prose to the pane's real width.
/**
 * @brief Implements mep.buffer_text_cols(id): returns the text column budget of the pane showing a buffer.
 * @param L Lua state; arg 1 is the buffer id.
 * @return Number of values pushed (1: the column count, or nil if no pane in the active tab shows that buffer).
 */
int l_buffer_text_cols(lua_State *L) {
    int id = (int)luaL_checkinteger(L, 1);
    int cols = editor_buffer_text_cols(lua_env_editor(L), id);
    if (cols <= 0) {
        lua_pushnil(L);
    } else {
        lua_pushinteger(L, cols);
    }
    return 1;
}

int l_buffer_workspace(lua_State *L) {
    int id = (int)luaL_checkinteger(L, 1);
    int ws = editor_buffer_workspace_id(lua_env_editor(L), id);
    if (ws < 0) {
        lua_pushnil(L);
    } else {
        lua_pushinteger(L, ws);
    }
    return 1;
}

// mep.buffer_cursor_row(id) -> row (1-indexed, matching mep.cursor()) of
// whichever pane in the active tab shows buffer id, or nil if no pane
// shows it -- unlike mep.cursor(), doesn't require that pane to be
// focused (kBuiltinStructure's split-pane outline uses this to track its
// source buffer's cursor while the outline pane itself has focus).
/**
 * @brief Implements mep.buffer_cursor_row(id): returns the cursor row of whichever pane in the active tab shows a given buffer.
 * @param L Lua state; arg 1 is the buffer id.
 * @return Number of values pushed (1: the 1-indexed row, or nil if no pane in the active tab shows that buffer).
 */
int l_buffer_cursor_row(lua_State *L) {
    int id = (int)luaL_checkinteger(L, 1);
    int row = editor_buffer_cursor_row(lua_env_editor(L), id);
    if (row < 0) {
        lua_pushnil(L);
    } else {
        lua_pushinteger(L, row + 1);
    }
    return 1;
}

int l_buffer_change_epoch(lua_State *L) {
    lua_pushinteger(L, lua_env_editor(L)->change_epoch_);
    return 1;
}

int l_buffer_save_epoch(lua_State *L) {
    lua_pushinteger(L, lua_env_editor(L)->save_epoch_);
    return 1;
}

// mep.now(): wall-clock seconds since program start (see Editor::Now()
// for why this exists instead of relying on Lua's os.clock(), which is
// CPU time).
int l_now(lua_State *L) {
    lua_pushnumber(L, lua_env_editor(L)->now_);
    return 1;
}
