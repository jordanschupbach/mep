#ifndef MEP_LUA_BIND_KEYMAP_H
#define MEP_LUA_BIND_KEYMAP_H

#ifdef __cplusplus
extern "C" {
#endif

struct lua_State;

int l_clipboard_get(struct lua_State *lua);
int l_clipboard_set(struct lua_State *lua);
int l_map(struct lua_State *lua);
int l_mapping_descriptions(struct lua_State *lua);
int l_leader_bindings(struct lua_State *lua);
int l_map_mod1(struct lua_State *lua);
int l_leader_map(struct lua_State *lua);
int l_cmd(struct lua_State *lua);
int l_open(struct lua_State *lua);
int l_pick_pane_open(struct lua_State *lua);
int l_command_names(struct lua_State *lua);

#ifdef __cplusplus
}
#endif

#endif
