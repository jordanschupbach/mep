#ifndef MEP_LUA_BIND_DECORATION_H
#define MEP_LUA_BIND_DECORATION_H

#ifdef __cplusplus
extern "C" {
#endif

struct lua_State;

int l_ns_decorations(struct lua_State *lua);
int l_deco_add(struct lua_State *lua);
int l_buffer_deco_add(struct lua_State *lua);

#ifdef __cplusplus
}
#endif

#endif
