#ifndef MEP_LUA_BIND_OFFICE_H
#define MEP_LUA_BIND_OFFICE_H

#ifdef __cplusplus
extern "C" {
#endif

struct lua_State;

int l_office_reload(struct lua_State *lua);
int l_office_theme(struct lua_State *lua);

#ifdef __cplusplus
}
#endif

#endif
