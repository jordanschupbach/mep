#include "lua_bind_collab.h"

#include "editor_collab.h"
#include "lua_bind_terminal.h"

#include "lauxlib.h"
#include "lua.h"

#include <limits.h>

static int cursor_index(lua_Integer value) {
    if (value <= 1) return 0;
    if (value > INT_MAX) return INT_MAX;
    return (int)value - 1;
}

int l_participant_set(lua_State *lua) {
    const char *id = luaL_checkstring(lua, 1);
    const char *name = luaL_checkstring(lua, 2);
    int buffer_id = (int)luaL_checkinteger(lua, 3);
    int row = cursor_index(luaL_checkinteger(lua, 4));
    int col = cursor_index(luaL_checkinteger(lua, 5));
    const char *status = lua_tostring(lua, 6);
    editor_collab_local_set(lua_binding_editor(lua), sv_from_cstr(id), sv_from_cstr(name), buffer_id,
                            row, col, sv_from_cstr(status));
    return 0;
}

int l_participant_clear(lua_State *lua) {
    const char *id = luaL_checkstring(lua, 1);
    editor_collab_local_clear(lua_binding_editor(lua), sv_from_cstr(id));
    return 0;
}

typedef struct LuaParticipantList {
    lua_State *lua;
    lua_Integer count;
} LuaParticipantList;

static void set_string(lua_State *lua, const char *key, StrView value) {
    lua_pushlstring(lua, value.len ? value.ptr : "", value.len);
    lua_setfield(lua, -2, key);
}

static void set_integer(lua_State *lua, const char *key, lua_Integer value) {
    lua_pushinteger(lua, value);
    lua_setfield(lua, -2, key);
}

static void push_participant(void *context, const EditorParticipant *p) {
    LuaParticipantList *list = context;
    lua_State *lua = list->lua;
    lua_createtable(lua, 0, 9);
    set_string(lua, "id", p->id);
    set_string(lua, "name", p->name);
    set_string(lua, "kind", p->agent ? SV_LIT("agent") : SV_LIT("human"));
    set_integer(lua, "buffer_id", p->buffer_id);
    lua_pushboolean(lua, p->has_location);
    lua_setfield(lua, -2, "has_location");
    if (p->has_location) {
        set_integer(lua, "row", (lua_Integer)p->row + 1);
        set_integer(lua, "col", (lua_Integer)p->col + 1);
    }
    set_string(lua, "status", p->status);
    set_integer(lua, "terminal_buffer_id", p->terminal_buffer_id);
    lua_rawseti(lua, -2, ++list->count);
}

int l_participants(lua_State *lua) {
    LuaParticipantList list = {.lua = lua};
    lua_newtable(lua);
    editor_collab_participants(lua_binding_editor(lua), push_participant, &list);
    return 1;
}
