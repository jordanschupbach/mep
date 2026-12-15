#ifndef MEP_LUA_BIND_RUNTIME_H
#define MEP_LUA_BIND_RUNTIME_H

#ifdef __cplusplus
extern "C" {
#endif

struct lua_State;

int l_platform(struct lua_State *lua);
int l_on_frame(struct lua_State *lua);
int l_cpu_count(struct lua_State *lua);
int l_clock(struct lua_State *lua);
int l_hook_profile(struct lua_State *lua);
int l_hook_stats(struct lua_State *lua);
int l_bundled_help_root(struct lua_State *lua);
int l_bundled_tool(struct lua_State *lua);
int l_native_file_dialog(struct lua_State *lua);
int l_audio_record_start(struct lua_State *lua);
int l_audio_record_stop(struct lua_State *lua);
int l_term_start(struct lua_State *lua);
int l_term_resize(struct lua_State *lua);

#ifdef __cplusplus
}
#endif

#endif
