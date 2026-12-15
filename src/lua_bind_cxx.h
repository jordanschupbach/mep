#ifndef MEP_LUA_BIND_CXX_H
#define MEP_LUA_BIND_CXX_H

// The mep.* bindings still written in C++ (lua_bind.cpp): formatters whose
// engines are still C++ (Stage 5). C linkage, so lua_bind_register.c can
// list them in kMepFuncs. The pure-C build (MEP_CXX=OFF) compiles
// src/pure_c/lua_bind_format_stubs.c in their place.

#ifdef __cplusplus
extern "C" {
#endif

struct lua_State;

int l_format_bash(struct lua_State *lua);
int l_format_sql(struct lua_State *lua);
int l_format_scheme(struct lua_State *lua);
int l_format_rust(struct lua_State *lua);
int l_format_crystal(struct lua_State *lua);
int l_format_csharp(struct lua_State *lua);

#ifdef __cplusplus
}
#endif

#endif
