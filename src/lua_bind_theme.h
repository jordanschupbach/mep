#ifndef MEP_LUA_BIND_THEME_H
#define MEP_LUA_BIND_THEME_H

#ifdef __cplusplus
extern "C" {
#endif

struct lua_State;

int l_colorscheme(struct lua_State *lua);
int l_theme_names(struct lua_State *lua);
int l_hl_for_file(struct lua_State *lua);

#ifdef __cplusplus
}
#endif

#endif
