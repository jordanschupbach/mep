#ifndef MEP_LUA_BIND_COMPLETE_H
#define MEP_LUA_BIND_COMPLETE_H

#ifdef __cplusplus
extern "C" {
#endif

struct lua_State;

int l_completion_scan_buffer_words(struct lua_State *lua);
int l_completion_path_prefix(struct lua_State *lua);
int l_completion_rank(struct lua_State *lua);
int l_completion_invalidate(struct lua_State *lua);
int l_completion_state(struct lua_State *lua);
int l_snippet_splice(struct lua_State *lua);
int l_snippet_jump(struct lua_State *lua);
int l_snippet_active(struct lua_State *lua);
int l_snippet_choice_cycle(struct lua_State *lua);
int l_snippet_info(struct lua_State *lua);

#ifdef __cplusplus
}
#endif

#endif
