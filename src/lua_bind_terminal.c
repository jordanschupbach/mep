#include "lua_bind_terminal.h"
#include "editor_term.h"

#include "lauxlib.h"
#include "lua.h"

#include <limits.h>

int l_terminal_here(lua_State *lua) {
    const char *command = luaL_optstring(lua, 1, "");
    lua_terminal_open_shell(lua_binding_editor(lua), command);
    return 0;
}

int l_terminal_here_argv(lua_State *lua) {
    luaL_checktype(lua, 1, LUA_TTABLE);
    const lua_Integer count = luaL_len(lua, 1);
    if (count <= 0) return luaL_error(lua, "terminal_here_argv: argv is empty");
    if (count > INT_MAX - 4) return luaL_error(lua, "terminal_here_argv: too many arguments");

    // Leave each string on the Lua stack through the synchronous spawn call.
    // In particular, numeric table entries become strings owned by Lua.
    luaL_checkstack(lua, (int)count + 4, "terminal argument list");
    // Preserve the optional title argument's stack position before pushing argv.
    lua_settop(lua, 2);
    const char **argv = lua_newuserdatauv(lua, (size_t)count * sizeof *argv, 0);
    StrView program = {0};
    for (lua_Integer i = 1; i <= count; ++i) {
        lua_rawgeti(lua, 1, i);
        if (!lua_isstring(lua, -1))
            return luaL_error(lua, "terminal_here_argv: argv[%d] is not a string", (int)i);
        size_t len;
        argv[i - 1] = lua_tolstring(lua, -1, &len);
        if (i == 1) program = sv_make(argv[0], len);
    }
    const char *title = luaL_optstring(lua, 2, "");
    lua_terminal_open_argv(lua_binding_editor(lua), argv, (size_t)count, program, title);
    return 0;
}

int l_is_terminal_buffer(lua_State *lua) {
    const int buffer = (int)luaL_checkinteger(lua, 1);
    lua_pushboolean(lua, editor_term_find(lua_binding_editor(lua), buffer) != NULL);
    return 1;
}

int l_terminal_write(lua_State *lua) {
    const int buffer = (int)luaL_checkinteger(lua, 1);
    size_t len;
    const char *text = luaL_checklstring(lua, 2, &len);
    const EditorTerminalSession *session = editor_term_find(lua_binding_editor(lua), buffer);
    const bool live = session && !session->exited;
    if (live) editor_term_write(session, sv_make(text, len));
    lua_pushboolean(lua, live);
    return 1;
}

int l_terminal_run_timer(lua_State *lua) {
    const int buffer = (int)luaL_checkinteger(lua, 1);
    EditorTerminalSession *session = editor_term_find(lua_binding_editor(lua), buffer);
    if (lua_isboolean(lua, 2) && !lua_toboolean(lua, 2)) {
        editor_term_timer_clear(session);
        lua_pushboolean(lua, false);
        return 1;
    }
    size_t len;
    const char *label = luaL_optlstring(lua, 2, "", &len);
    lua_pushboolean(lua, editor_term_timer_start(session, lua_terminal_now(), sv_make(label, len)));
    return 1;
}

int l_terminal_paste(lua_State *lua) {
    const int buffer = (int)luaL_checkinteger(lua, 1);
    size_t len;
    const char *text = luaL_checklstring(lua, 2, &len);
    EditorTerminalSession *session = editor_term_find(lua_binding_editor(lua), buffer);
    const int result = editor_term_paste(session, sv_make(text, len), false);
    lua_pushboolean(lua, result >= 0);
    lua_pushboolean(lua, result == 1);
    return 2;
}

int l_terminal_info(lua_State *lua) {
    const int buffer = (int)luaL_checkinteger(lua, 1);
    const EditorTerminalSession *session = editor_term_find(lua_binding_editor(lua), buffer);
    if (!session) {
        lua_pushnil(lua);
        return 1;
    }

    lua_createtable(lua, 0, 3);
    const StrView title = editor_term_session_title(session);
    lua_pushlstring(lua, title.ptr ? title.ptr : "", title.len);
    lua_setfield(lua, -2, "title");
    lua_pushboolean(lua, session->exited);
    lua_setfield(lua, -2, "exited");
    lua_pushinteger(lua, session->exit_code);
    lua_setfield(lua, -2, "exit_code");

    const RunTimer *timer = &session->run_timer;
    if (timer->state != RUN_TIMER_IDLE) {
        const bool done = timer->state == RUN_TIMER_DONE;
        lua_pushstring(lua, done ? "done" : "running");
        lua_setfield(lua, -2, "run_state");
        if (!done || timer->duration >= 0) {
            lua_pushnumber(lua, done ? timer->duration : editor_term_timer_elapsed(session, lua_terminal_now()));
            lua_setfield(lua, -2, "run_seconds");
        }
    }
    return 1;
}
