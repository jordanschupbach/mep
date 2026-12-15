#ifndef MEP_LUA_BIND_GIT_H
#define MEP_LUA_BIND_GIT_H

#ifdef __cplusplus
extern "C" {
#endif

struct lua_State;
int l_git_gutter_refresh_native(struct lua_State *lua);
int l_git_gutter_tick(struct lua_State *lua);
int l_git_gutter_invalidate(struct lua_State *lua);
int l_git_gutter_clear(struct lua_State *lua);
int l_git_gutter_summary(struct lua_State *lua);
int l_git_next_hunk_row(struct lua_State *lua);
int l_git_prev_hunk_row(struct lua_State *lua);
int l_git_preview_hunk_text(struct lua_State *lua);
int l_git_reset_hunk_native(struct lua_State *lua);
int l_git_stage_hunk(struct lua_State *lua);

#ifdef __cplusplus
}
#endif

#endif
