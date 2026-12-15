// The pure-C build's stand-ins for the formatter bindings in lua_bind.cpp
// (plans/PURE_C_SPRINT_PLAN.md S1). These formatters' engines are still
// C++, so the MEP_CXX=OFF build has none: each binding returns the usual
// failure triple (nil, message, nil) and `gf` reports it like any other
// formatter error, leaving the buffer alone.

#include "lua_bind_cxx.h"

#include "lauxlib.h"
#include "lua.h"

static int not_built(lua_State *L, const char *message) {
    luaL_checkstring(L, 1);
    lua_pushnil(L);
    lua_pushstring(L, message);
    lua_pushnil(L);
    return 3;
}

#define MEP_PURE_C_FORMAT_STUB(fn, lang) \
    int fn(lua_State *L) { return not_built(L, lang " formatter is not in the pure-C build of mep yet"); }

MEP_PURE_C_FORMAT_STUB(l_format_bash, "the Bash")
MEP_PURE_C_FORMAT_STUB(l_format_sql, "the SQL")
MEP_PURE_C_FORMAT_STUB(l_format_scheme, "the Scheme")
MEP_PURE_C_FORMAT_STUB(l_format_rust, "the Rust")
MEP_PURE_C_FORMAT_STUB(l_format_crystal, "the Crystal")
MEP_PURE_C_FORMAT_STUB(l_format_csharp, "the C#")
