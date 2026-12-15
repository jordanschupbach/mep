#ifndef MEP_LUA_BIND_JOB_H
#define MEP_LUA_BIND_JOB_H

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

struct lua_State;

// mep.opt.search_system_rg: route `rg` to the binary on PATH instead of
// the builtin search.
bool lua_search_prefers_system_rg(struct lua_State *lua);

int l_job_start(struct lua_State *lua);
int l_job_write(struct lua_State *lua);
int l_job_close_stdin(struct lua_State *lua);
int l_job_kill(struct lua_State *lua);
int l_job_is_running(struct lua_State *lua);
int l_defer(struct lua_State *lua);

#ifdef __cplusplus
}
#endif

#endif
