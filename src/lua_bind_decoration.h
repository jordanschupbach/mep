#ifndef MEP_LUA_BIND_DECORATION_H
#define MEP_LUA_BIND_DECORATION_H

struct lua_State;

int l_ns_decorations(struct lua_State *lua);
int l_ns_version(struct lua_State *lua);
int l_deco_add(struct lua_State *lua);
int l_buffer_deco_add(struct lua_State *lua);

#endif
