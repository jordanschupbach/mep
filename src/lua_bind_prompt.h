#ifndef MEP_LUA_BIND_PROMPT_H
#define MEP_LUA_BIND_PROMPT_H

#ifdef __cplusplus
extern "C" {
#endif

struct lua_State;

int l_ui_input(struct lua_State *lua);
int l_ui_select(struct lua_State *lua);
int l_print(struct lua_State *lua);

#ifdef __cplusplus
}
#endif

#endif
