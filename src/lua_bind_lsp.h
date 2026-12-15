#ifndef MEP_LUA_BIND_LSP_H
#define MEP_LUA_BIND_LSP_H

#ifdef __cplusplus
extern "C" {
#endif

struct lua_State;

int l_lsp_start(struct lua_State *lua);
int l_lsp_connect(struct lua_State *lua);
int l_lsp_request(struct lua_State *lua);
int l_lsp_notify(struct lua_State *lua);
int l_lsp_write_pending(struct lua_State *lua);
int l_lsp_on_request(struct lua_State *lua);
int l_lsp_on_notification(struct lua_State *lua);
int l_lsp_stop(struct lua_State *lua);
int l_lsp_is_running(struct lua_State *lua);

#ifdef __cplusplus
}
#endif

#endif
