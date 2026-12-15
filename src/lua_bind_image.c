#include "lua_bind_image.h"
#include "editor_image.h"
#include "lua_bind_terminal.h"

#include "lauxlib.h"
#include "lua.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

static uint32_t read_be32(const unsigned char *bytes) {
    return ((uint32_t)bytes[0] << 24) | ((uint32_t)bytes[1] << 16) | ((uint32_t)bytes[2] << 8) | bytes[3];
}

int l_image_size(lua_State *lua) {
    static const unsigned char png_signature[] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n'};
    const char *path = luaL_checkstring(lua, 1);
    FILE *file = fopen(path, "rb");
    if (!file) return 0;
    unsigned char header[24];
    size_t count = fread(header, 1, sizeof header, file);
    fclose(file);
    if (count != sizeof header || memcmp(header, png_signature, sizeof png_signature) != 0) return 0;
    lua_pushinteger(lua, (lua_Integer)read_be32(header + 16));
    lua_pushinteger(lua, (lua_Integer)read_be32(header + 20));
    return 2;
}

static int optional_ref(lua_State *lua, int index) {
    if (lua_isnoneornil(lua, index)) return 0;
    lua_pushvalue(lua, index);
    return luaL_ref(lua, LUA_REGISTRYINDEX);
}

int l_image_set_nav(lua_State *lua) {
    int buffer_id = (int)luaL_checkinteger(lua, 1);
    int prev_ref = optional_ref(lua, 2);
    int next_ref = optional_ref(lua, 3);
    ImageSession *session = editor_image_find(lua_binding_editor(lua), buffer_id);
    if (session) {
        session->nav_prev_ref = prev_ref;
        session->nav_next_ref = next_ref;
    }
    return 0;
}

int l_image_set_return(lua_State *lua) {
    int buffer_id = (int)luaL_checkinteger(lua, 1);
    int ref = optional_ref(lua, 2);
    ImageSession *session = editor_image_find(lua_binding_editor(lua), buffer_id);
    if (session) session->return_ref = ref;
    return 0;
}

int l_image_set_theme(lua_State *lua) {
    int buffer_id = (int)luaL_checkinteger(lua, 1);
    ImageSession *session = editor_image_find(lua_binding_editor(lua), buffer_id);
    if (session) session->theme_colors = lua_toboolean(lua, 2);
    return 0;
}

int l_image_get_theme(lua_State *lua) {
    int buffer_id = (int)luaL_checkinteger(lua, 1);
    const ImageSession *session = editor_image_find(lua_binding_editor(lua), buffer_id);
    if (session) lua_pushboolean(lua, session->theme_colors);
    else lua_pushnil(lua);
    return 1;
}
