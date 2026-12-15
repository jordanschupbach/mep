#ifndef MEP_LUA_BIND_HOOKS_H
#define MEP_LUA_BIND_HOOKS_H

#ifdef __cplusplus
extern "C" {
#endif

struct lua_State;

int l_set_completion_source(struct lua_State *lua);
int l_set_completion_accept_hook(struct lua_State *lua);
int l_set_completion_resolve_hook(struct lua_State *lua);
int l_clear_inline_suggestion(struct lua_State *lua);
int l_set_inline_suggestion_accept_hook(struct lua_State *lua);
int l_set_insert_tab_hook(struct lua_State *lua);
int l_set_on_directory_open(struct lua_State *lua);
int l_set_on_quit_unsaved(struct lua_State *lua);

#ifdef __cplusplus
}
#endif

#endif
