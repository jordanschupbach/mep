#ifndef MEP_LUA_BIND_ACTIVITY_H
#define MEP_LUA_BIND_ACTIVITY_H

#ifdef __cplusplus
extern "C" {
#endif

struct lua_State;
int l_activity_todo_load(struct lua_State *lua);
int l_activity_todo_save(struct lua_State *lua);
int l_activity_todo_clock_status(struct lua_State *lua);
int l_activity_todo_clock_start(struct lua_State *lua);
int l_activity_todo_clock_stop(struct lua_State *lua);
int l_activity_todo_retitle(struct lua_State *lua);
int l_activity_todo_archive(struct lua_State *lua);
int l_activity_todo_move(struct lua_State *lua);
int l_activity_test_failure_lines(struct lua_State *lua);

#ifdef __cplusplus
}
#endif

#endif
