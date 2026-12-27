#ifndef MEP_LUA_BIND_FORMATTERS_H
#define MEP_LUA_BIND_FORMATTERS_H

// The mep.format_* bindings for mep's own formatters, each in its own
// lua_bind_<lang>.c, listed in lua_bind_register.c's kMepFuncs.

struct lua_State;

int l_format_bash(struct lua_State *lua);
int l_format_d(struct lua_State *lua);
int l_format_haskell(struct lua_State *lua);
int l_format_sql(struct lua_State *lua);
int l_format_scheme(struct lua_State *lua);
int l_format_rust(struct lua_State *lua);
int l_format_crystal(struct lua_State *lua);
int l_format_csharp(struct lua_State *lua);

#endif
