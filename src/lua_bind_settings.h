#ifndef MEP_LUA_BIND_SETTINGS_H
#define MEP_LUA_BIND_SETTINGS_H

#ifdef __cplusplus
extern "C" {
#endif

struct lua_State;

int l_run_config_load(struct lua_State *lua);
int l_run_config_save(struct lua_State *lua);
int l_settings_load(struct lua_State *lua);
int l_settings_save(struct lua_State *lua);
int l_settings_path(struct lua_State *lua);
int l_set_option(struct lua_State *lua);

#ifdef __cplusplus
}
#endif

#endif
