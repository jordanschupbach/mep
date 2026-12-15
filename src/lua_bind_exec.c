#include "lua_bind_exec.h"

#include "editor_exec_state.h"
#include "lua_bind_terminal.h"

#include "lauxlib.h"
#include "lua.h"

int l_browser_open(lua_State *lua) {
    const char *target = luaL_optstring(lua, 1, "");
    Str why = STR_INIT;
    const bool opened = lua_exec_browser_open(lua_binding_editor(lua), target, &why);
    lua_pushboolean(lua, opened);
    if (!opened) lua_pushstring(lua, str_cstr(&why));
    str_free(&why);
    return opened ? 1 : 2;
}

int l_browser(lua_State *lua) {
    const char *action = luaL_checkstring(lua, 1);
    const char *arg = luaL_optstring(lua, 2, "");
    lua_pushboolean(lua, lua_exec_browser_action(lua_binding_editor(lua), action, arg));
    return 1;
}

int l_browser_url(lua_State *lua) {
    const struct EditorState *editor = lua_binding_editor(lua);
    Str url = STR_INIT;
    if (editor_exec_browser_url(editor, lua_exec_current_buffer(editor), &url))
        lua_pushstring(lua, str_cstr(&url));
    else lua_pushnil(lua);
    str_free(&url);
    return 1;
}
