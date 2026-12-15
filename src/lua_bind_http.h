#ifndef MEP_LUA_BIND_HTTP_H
#define MEP_LUA_BIND_HTTP_H

#ifdef __cplusplus
extern "C" {
#endif

struct lua_State;

int l_http_get(struct lua_State *lua);
int l_http_serve(struct lua_State *lua);
int l_http_stop(struct lua_State *lua);
int l_http_servers(struct lua_State *lua);

#ifdef __cplusplus
}
#endif

#endif
