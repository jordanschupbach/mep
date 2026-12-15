#ifndef MEP_LUA_BIND_NOTIFY_H
#define MEP_LUA_BIND_NOTIFY_H

#ifdef __cplusplus
extern "C" {
#endif

struct lua_State;

int l_notify(struct lua_State *lua);
int l_notify_sidebar_id(struct lua_State *lua);
int l_notify_refresh_pane(struct lua_State *lua);
int l_notify_toast_level(struct lua_State *lua);
int l_notify_unread(struct lua_State *lua);

#ifdef __cplusplus
}
#endif

#endif
