#include "lua_bind_formatters.h"
#include "crystal_format_api.h"
#include "lauxlib.h"

// mep.format_crystal(text) -> the text formatted as Crystal, or nil plus an error message
//
// mep's own Crystal formatter (crystal_format_api.h), the builtin behind `gf`
// in a .cr buffer -- a port of `crystal tool format`, no crystal binary.
// Crystal's formatter has no options and no line width. On a file that
// does not parse (the compiler's own syntax error), or a result it cannot
// prove is the same program, it returns nil, the reason and the 1-based line.
int l_format_crystal(lua_State *L) {
    size_t len = 0;
    const char *src = luaL_checklstring(L, 1, &len);
    CrystalFormatResult r = crystal_format_source(sv_make(src, len), true);
    if (r.ok) {
        lua_pushlstring(L, str_cstr(&r.text), r.text.len);
    } else {
        lua_pushnil(L);
        lua_pushlstring(L, str_cstr(&r.error), r.error.len);
        if (r.error_line > 0) lua_pushinteger(L, r.error_line);
        else lua_pushnil(L);
    }
    str_free(&r.text);
    str_free(&r.error);
    return r.ok ? 1 : 3;
}
