// Small mep.* bindings with no area of their own: confirmation prompt,
// terminal send targets, environment and direnv, projects, quick jump,
// the window title bar and a few toggles (the C++ editor through
// editor_bridge.h).

#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L  // setenv, unsetenv
#endif

#include "lua_bind_misc.h"

#include "editor_bridge.h"
#include "editor_notify.h"
#include "editor_state.h"
#include "gfx/platform.h"
#include "lua_env.h"
#include "lua_bind_picker.h"
#include "platform_compat.h"

#include "lauxlib.h"
#include "lua.h"

#include <stdlib.h>

// mep.stt_set_recording(bool): sets the tab bar's speech-to-text
// recording indicator on/off -- purely a display flag, see
// Editor::stt_recording_'s own comment; the recording process itself is
// entirely Lua/job-driven (mep.stt_toggle).
/**
 * @brief Implements mep.stt_set_recording(bool): sets the tab bar's speech-to-text recording indicator.
 * @param L Lua state; arg 1 is the boolean recording state.
 * @return Number of values pushed (0).
 */
int l_stt_set_recording(lua_State *L) {
    lua_env_editor(L)->stt_recording_ = lua_toboolean(L, 1);
    return 0;
}

// mep.ui_confirm(message, default_yes, on_done): on_done(true/false) always.
/**
 * @brief Implements mep.ui_confirm(message, default_yes, on_done): shows a yes/no confirmation prompt and calls on_done with the choice.
 * @param L Lua state; arg 1 is the message, arg 2 the default choice, arg 3 the callback.
 * @return Number of values pushed (0).
 */
int l_ui_confirm(lua_State *L) {
    const char *msg = luaL_checkstring(L, 1);
    bool default_yes = lua_toboolean(L, 2);
    luaL_checktype(L, 3, LUA_TFUNCTION);
    lua_pushvalue(L, 3);
    int ref = luaL_ref(L, LUA_REGISTRYINDEX);
    editor_confirm_begin(lua_env_editor(L), msg, default_yes, ref);
    return 0;
}

// mep.dap_toggle_breakpoint(): see Editor::DapToggleBreakpoint.
/**
 * @brief Implements mep.dap_toggle_breakpoint(): toggles a debugger breakpoint at the cursor's current line.
 * @param L Lua state.
 * @return Number of values pushed (0).
 */
int l_dap_toggle_breakpoint(lua_State *L) {
    editor_dap_toggle_breakpoint(lua_env_editor(L));
    return 0;
}

// mep.termsend_register(source, target) -> bool: see Editor::TermsendRegister
// (notifies + returns false itself if `target` isn't a live terminal buffer).
/**
 * @brief Implements mep.termsend_register(source, target): registers a source buffer's default termsend target.
 * @param L Lua state; arg 1 is the source buffer id, arg 2 the target terminal buffer id.
 * @return Number of values pushed (1: false if target isn't a live terminal buffer).
 */
int l_termsend_register(lua_State *L) {
    int source = (int)luaL_checkinteger(L, 1);
    int target = (int)luaL_checkinteger(L, 2);
    lua_pushboolean(L, editor_termsend_register(lua_env_editor(L), source, target));
    return 1;
}

// mep.termsend_target(source) -> target buffer id, or nil if none
// registered or its registered target is no longer a live terminal buffer.
/**
 * @brief Implements mep.termsend_target(source): looks up the registered termsend target buffer for a source buffer.
 * @param L Lua state; arg 1 is the source buffer id.
 * @return Number of values pushed (1: the target buffer id, or nil if none registered or the target is no longer a live terminal).
 */
int l_termsend_target(lua_State *L) {
    int source = (int)luaL_checkinteger(L, 1);
    int target = editor_termsend_target(lua_env_editor(L), source);
    if (target <= 0) {
        lua_pushnil(L);
        return 1;
    }
    lua_pushinteger(L, target);
    return 1;
}

/**
 * @brief Implements mep.termsend_unregister(source): removes a source buffer's registered termsend target.
 * @param L Lua state; arg 1 is the source buffer id.
 * @return Number of values pushed (0).
 */
int l_termsend_unregister(lua_State *L) {
    int source = (int)luaL_checkinteger(L, 1);
    editor_termsend_unregister(lua_env_editor(L), source);
    return 0;
}

// mep.setenv(name, value)/mep.unsetenv(name): set or clear a variable in
// mep's own process environment -- kBuiltinDirenv's way of actually
// applying (or reverting) a project's `direnv export json` output. A job
// or terminal spawned afterward (Job's fork()+execvp(), job.cpp) inherits
// the ambient process environment automatically, so nothing else needs to
// plumb this through explicitly; anything already running when this is
// called keeps its own already-inherited copy, same as a real shell.
/**
 * @brief Implements mep.setenv(name, value): sets a variable in this process's environment.
 * @param L Lua state; arg 1 the variable name, arg 2 its value.
 * @return Number of values pushed (0).
 */
int l_setenv(lua_State *L) {
    const char *name = luaL_checkstring(L, 1);
    const char *value = luaL_checkstring(L, 2);
    setenv(name, value, 1);
    return 0;
}

/**
 * @brief Implements mep.unsetenv(name): clears a variable from this process's environment.
 * @param L Lua state; arg 1 the variable name.
 * @return Number of values pushed (0).
 */
int l_unsetenv(lua_State *L) {
    const char *name = luaL_checkstring(L, 1);
    unsetenv(name);
    return 0;
}

// mep.direnv_set_active(active): what the status bar's direnv chip shows
// -- see Editor::SetDirenvActive.
/**
 * @brief Implements mep.direnv_set_active(active): sets the status bar's direnv chip state.
 * @param L Lua state; arg 1 whether direnv's environment is currently applied.
 * @return Number of values pushed (0).
 */
int l_direnv_set_active(lua_State *L) {
    lua_env_editor(L)->direnv_active_ = lua_toboolean(L, 1) != 0;
    return 0;
}

// mep.direnv_set_pending(pending) / mep.direnv_pending(): whether a
// `direnv export` is in flight -- see Editor::SetDirenvPending.
/**
 * @brief Implements mep.direnv_set_pending(pending): marks a direnv export as in flight (notebook runs wait).
 * @param L Lua state; arg 1 whether an export is running.
 * @return Number of values pushed (0).
 */
int l_direnv_set_pending(lua_State *L) {
    editor_direnv_set_pending(lua_env_editor(L), lua_toboolean(L, 1) != 0);
    return 0;
}

/**
 * @brief Implements mep.direnv_pending(): whether a direnv export is in flight.
 * @param L Lua state.
 * @return Number of values pushed (1).
 */
int l_direnv_pending(lua_State *L) {
    lua_pushboolean(L, lua_env_editor(L)->direnv_pending_ ? 1 : 0);
    return 1;
}

// mep.file_preview_visual(buffer_id, title, path): show an image or a
// PDF's first page in the file preview float, decoded once the cursor
// has rested on it for a moment.
/**
 * @brief Implements mep.file_preview_visual(buffer_id, title, path): shows a picture or PDF page in the file preview float.
 * @param L Lua state; arg 1 the anchor buffer id, arg 2 the caption, arg 3 the image or PDF path.
 * @return Number of values pushed (0).
 */
int l_file_preview_visual(lua_State *L) {
    const int buffer_id = (int)luaL_checkinteger(L, 1);
    const char *title = luaL_checkstring(L, 2);
    const char *path = luaL_checkstring(L, 3);
    editor_file_preview_visual(lua_env_editor(L), buffer_id, title, path);
    return 0;
}

// mep.file_preview_clear(): hide the file preview float.
/**
 * @brief Implements mep.file_preview_clear(): hides the file preview float.
 * @param L Lua state (no arguments).
 * @return Number of values pushed (0).
 */
int l_file_preview_clear(lua_State *L) {
    editor_file_preview_clear(lua_env_editor(L));
    return 0;
}

/**
 * @brief Implements mep.roam_graph_close(): closes the Roam graph overlay without invoking its on_select callback.
 * @param L Lua state.
 * @return Number of values pushed (0).
 */
int l_roam_graph_close(lua_State *L) {
    editor_roam_graph_close(lua_env_editor(L));
    return 0;
}

/**
 * @brief Implements mep.project_add(path): adds a path to the persisted project-root list.
 * @param L Lua state; arg 1 is the path to add.
 * @return Number of values pushed (1: whether the project list was saved).
 */
int l_project_add(lua_State *L) {
    const char *path = luaL_checkstring(L, 1);
    EditorState *ed = lua_env_editor(L);
    const bool ok = editor_project_add(ed, path);
    if (!ok)
        editor_notify_push(ed, SV_LIT("Could not save project list; check the data directory is writable"),
                           EDITOR_NOTIFY_ERROR, sv_make("", 0), NULL, 0, 0, 0, false);
    lua_pushboolean(L, ok);
    return 1;
}

/**
 * @brief Implements mep.project_remove(path): removes a path from the persisted project-root list.
 * @param L Lua state; arg 1 is the path to remove.
 * @return Number of values pushed (0).
 */
int l_project_remove(lua_State *L) {
    const char *path = luaL_checkstring(L, 1);
    editor_project_remove(lua_env_editor(L), path);
    return 0;
}

/** @brief Implements mep.workspace_set_worktree_dir(dir): backs mep.opt.worktree_dir. */
int l_workspace_set_worktree_dir(lua_State *L) {
    const char *dir = lua_tostring(L, 1);
    editor_worktree_dir_override_set(lua_env_editor(L), dir ? dir : "");
    return 0;
}

/**
 * @brief Implements mep.workspace_change_epoch(): counter bumped on every workspace/project change, for mep.on_workspace_changed.
 * @param L Lua state.
 * @return Number of values pushed (1).
 */
int l_workspace_change_epoch(lua_State *L) {
    lua_pushinteger(L, lua_env_editor(L)->workspace_change_epoch_);
    return 1;
}

// mep.colorize(): see Editor::Colorize. Bound directly, no wrapper.
/**
 * @brief Implements mep.colorize(): re-runs syntax highlighting for the current buffer.
 * @param L Lua state.
 * @return Number of values pushed (0).
 */
int l_colorize(lua_State *L) {
    editor_colorize(lua_env_editor(L));
    return 0;
}

// mep.hint_jump() (Phase 13).
int l_hint_jump(lua_State *L) {
    editor_hints_begin(lua_env_editor(L));
    return 0;
}

// mep.quick_jump(query?): Editor::BeginQuickJump (TODO.org "quickjump
// capability") -- the typed-query jump kBuiltinQuickJump binds to `s`. An
// optional query is fed exactly as if typed (so a unique match jumps at
// once), which together with mep.quick_jump_matches()/quick_jump_pick()
// below makes the whole flow scriptable -- and testable over the agent
// socket without synthetic keyboard input.
int l_quick_jump(lua_State *L) {
    EditorState *ed = lua_env_editor(L);
    editor_quick_jump_begin(ed);
    if (lua_gettop(L) >= 1 && lua_isstring(L, 1)) editor_quick_jump_feed(ed, lua_tostring(L, 1));
    return 0;
}

// mep.quick_jump_pick(label) -> true if a current match carried that label
// (and the jump happened, focusing its pane when it's another one).
int l_quick_jump_pick(lua_State *L) {
    lua_pushboolean(L, editor_quick_jump_pick(lua_env_editor(L), luaL_checkstring(L, 1)) ? 1 : 0);
    return 1;
}

/**
 * @brief Implements mep.titlebar_supported(): whether the window's own title bar (macOS's traffic-light strip) can be hidden here.
 * @param L Lua state.
 * @return Number of values pushed (1: boolean).
 */
int l_titlebar_supported(lua_State *L) {
    lua_pushboolean(L, gfx_supports_window_title_bar_toggle() ? 1 : 0);
    return 1;
}

/**
 * @brief Implements mep.titlebar_visible(): whether the window's own title bar is showing (always true where it can't be hidden).
 * @param L Lua state.
 * @return Number of values pushed (1: boolean).
 */
int l_titlebar_visible(lua_State *L) {
    lua_pushboolean(L, gfx_is_window_title_bar_visible() ? 1 : 0);
    return 1;
}

/**
 * @brief Implements mep.titlebar_set_visible(on): shows or hides the window's own title bar; a no-op where unsupported.
 * @param L Lua state; arg 1 is the boolean visibility.
 * @return Number of values pushed (0).
 */
int l_titlebar_set_visible(lua_State *L) {
    gfx_set_window_title_bar_visible(lua_toboolean(L, 1) != 0);
    return 0;
}

// mep.file_preview_text(buffer_id, title, text [, spans]): show `text` in
// the file preview float beside the pane showing buffer_id (see
// Editor::FilePreview). `spans` has mep.picker_set_preview's shape.
/**
 * @brief Implements mep.file_preview_text(buffer_id, title, text, spans): shows text in the file preview float.
 * @param L Lua state; arg 1 the anchor buffer id, arg 2 the caption, arg 3 the text, optional arg 4 highlight spans.
 * @return Number of values pushed (0).
 */
int l_file_preview_text(lua_State *L) {
    const int buffer_id = (int)luaL_checkinteger(L, 1);
    const char *title = luaL_checkstring(L, 2);
    size_t len = 0;
    const char *text = luaL_checklstring(L, 3, &len);
    lua_settop(L, 4);  // the box must not stand in for a missing argument
    PickerHlSpanList *spans = lua_picker_span_box(L);
    lua_read_preview_spans(L, 4, spans);
    editor_file_preview_text(lua_env_editor(L), buffer_id, title, sv_make(text, len), spans);
    lua_env_box_free(spans);
    return 0;
}
