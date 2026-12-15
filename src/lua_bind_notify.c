// mep.notify* -- notifications, toasts and the history panel (editor_notify.c).

#include "lua_bind_notify.h"

#include "editor_bridge.h"
#include "editor_notify.h"
#include "editor_state.h"
#include "lua_env.h"

#include "lauxlib.h"
#include "lua.h"

#include <string.h>

static const char *level_name(EditorNotifyLevel level) {
    return level == EDITOR_NOTIFY_ERROR  ? "error"
           : level == EDITOR_NOTIFY_WARN ? "warn"
           : level == EDITOR_NOTIFY_INFO ? "info"
                                         : "debug";
}

// mep.notify(msg [, level]): level is "debug"/"info"(default)/"warn"/
// "error". Single choke point for the whole app's messages (Phase 6) --
// feeds a persistent history entry (badged on the tab bar's Notifications
// button until viewed), still updates the status line the way this always
// has, and pops a toast only at or above mep.notify_toast_level's
// threshold (warn by default).
/**
 * @brief Implements mep.notify(msg [, level]): records a notification in the history (badging the Notifications button) and the status line; warn/error (see mep.notify_toast_level) also pop a toast.
 * @param L Lua state; arg 1 is the message text, optional arg 2 is the level ("debug"/"info"/"warn"/"error", default "info").
 * @return Number of values pushed (0).
 */
int l_notify(lua_State *L) {
    size_t len = 0;
    const char *s = luaL_checklstring(L, 1, &len);
    EditorNotifyLevel level = EDITOR_NOTIFY_INFO;
    if (lua_gettop(L) >= 2 && lua_isstring(L, 2)) {
        const char *lvl = lua_tostring(L, 2);
        if (strcmp(lvl, "error") == 0) level = EDITOR_NOTIFY_ERROR;
        else if (strcmp(lvl, "warn") == 0) level = EDITOR_NOTIFY_WARN;
        else if (strcmp(lvl, "debug") == 0) level = EDITOR_NOTIFY_DEBUG;
    }
    editor_notify_push(lua_env_editor(L), sv_make(s, len), level, sv_make("", 0), NULL, 0, 0, 0, false);
    return 0;
}

// mep.notify_sidebar_id()/mep.notify_refresh_pane(): the Notifications
// panel's ensure+render step, split out the same way mep.activity_todo_
// panel/mep_activity_todo_sidebar_id are for the Lua-owned sidebars --
// kBuiltinActivityBar's own mep.notify_open_pane (Lua, <leader>nn) calls
// these then positions/inserts the pane itself via mep.right_sidebar_
// position_pane + mep.sidebar_open_pane(id), since this panel is owned
// entirely in C++ (Editor::RefreshNotifyPane/NotifySidebarId) unlike the
// Lua-owned Todo/Tests sidebars.
/**
 * @brief Implements mep.notify_sidebar_id(): returns the Notifications SidebarInstance id, creating it if needed.
 * @param L Lua state.
 * @return Number of values pushed (1: the sidebar id).
 */
int l_notify_sidebar_id(lua_State *L) {
    lua_pushinteger(L, editor_notify_sidebar_id(lua_env_editor(L)));
    return 1;
}

/**
 * @brief Implements mep.notify_refresh_pane(): ensures the Notifications sidebar exists, refreshes
 * its content, and closes any currently-docked view.
 * @param L Lua state.
 * @return Number of values pushed (0).
 */
int l_notify_refresh_pane(lua_State *L) {
    editor_notify_refresh_pane(lua_env_editor(L));
    return 0;
}

// mep.notify_toast_level([level]): the lowest level that still pops a
// toast -- "debug"/"info"/"warn"(default)/"error", or "none" to keep every
// message in the history + status line only. Returns the level in force
// (after applying the argument, if one was given), so a bare call reads it.
/**
 * @brief Implements mep.notify_toast_level([level]): sets (when given "debug"/"info"/"warn"/"error"/"none") and returns the lowest notification level that pops a toast; lower levels only reach the history and status line.
 * @param L Lua state; optional arg 1 is the new threshold name.
 * @return Number of values pushed (1): the threshold name now in force.
 */
int l_notify_toast_level(lua_State *L) {
    EditorState *ed = lua_env_editor(L);
    if (lua_gettop(L) >= 1 && !lua_isnil(L, 1)) {
        const char *lvl = luaL_checkstring(L, 1);
        if (strcmp(lvl, "none") == 0 || strcmp(lvl, "off") == 0) {
            ed->notify_toasts_enabled_ = false;
        } else {
            EditorNotifyLevel level;
            if (strcmp(lvl, "error") == 0) level = EDITOR_NOTIFY_ERROR;
            else if (strcmp(lvl, "warn") == 0) level = EDITOR_NOTIFY_WARN;
            else if (strcmp(lvl, "info") == 0) level = EDITOR_NOTIFY_INFO;
            else if (strcmp(lvl, "debug") == 0) level = EDITOR_NOTIFY_DEBUG;
            else return luaL_error(L, "mep.notify_toast_level: expected debug/info/warn/error/none, got '%s'", lvl);
            ed->notify_toasts_enabled_ = true;
            ed->notify_toast_min_level_ = level;
        }
    }
    lua_pushstring(L, ed->notify_toasts_enabled_ ? level_name(ed->notify_toast_min_level_) : "none");
    return 1;
}

// mep.notify_unread(): how many info-or-higher notifications arrived since
// the Notifications panel was last viewed -- the number behind the badge
// on the tab bar's bell -- plus the highest level among them.
/**
 * @brief Implements mep.notify_unread(): returns the count of notifications not yet viewed in the Notifications panel and the highest level among them ("debug" when none).
 * @param L Lua state.
 * @return Number of values pushed (2): the unread count and the highest unread level name.
 */
int l_notify_unread(lua_State *L) {
    const EditorState *ed = lua_env_editor(L);
    lua_pushinteger(L, editor_notify_unread_count(ed));
    lua_pushstring(L, level_name(editor_notify_unread_max_level(ed)));
    return 2;
}
