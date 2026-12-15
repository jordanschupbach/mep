#ifndef MEP_LUA_BIND_GIT_REPO_H
#define MEP_LUA_BIND_GIT_REPO_H

#ifdef __cplusplus
extern "C" {
#endif

struct lua_State;

int l_git_run(struct lua_State *lua);
int l_git_supported(struct lua_State *lua);
int l_git_use_cli(struct lua_State *lua);
int l_git_toplevel(struct lua_State *lua);
int l_git_status(struct lua_State *lua);
int l_git_log(struct lua_State *lua);

#ifdef __cplusplus
}
#endif

#endif
