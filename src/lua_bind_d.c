#include "lua_bind_formatters.h"
#include "d_format.h"
#include "lauxlib.h"
#include "lua.h"

// mep.format_d(text[, width[, spec]]) -> the text formatted as D, or nil plus an error message
//
// mep's own D formatter (d_format.h), the builtin behind `gf` in a
// D buffer: a port of dfmt at its defaults. `width` is dfmt's soft limit
// (80); `spec` is the mep.format_languages entry: its `indent` (columns)
// and `max_width` (dfmt's hard limit, 120) are the formatter's options. On
// failure it returns nil, the reason and the 1-based line.
int l_format_d(lua_State *L) {
    size_t len = 0;
    const char *src = luaL_checklstring(L, 1, &len);
    DFormatOptions opt = d_format_defaults();
    if (lua_type(L, 2) == LUA_TNUMBER) {
        const lua_Integer w = lua_tointeger(L, 2);
        if (w >= 20 && w <= 1000) opt.width = (int)w;
    }
    if (lua_istable(L, 3)) {
        lua_getfield(L, 3, "indent");
        if (lua_type(L, -1) == LUA_TNUMBER) {
            const lua_Integer n = lua_tointeger(L, -1);
            if (n > 0 && n <= 16) opt.indent = (int)n;
        }
        lua_pop(L, 1);
        lua_getfield(L, 3, "max_width");
        if (lua_type(L, -1) == LUA_TNUMBER) {
            const lua_Integer n = lua_tointeger(L, -1);
            if (n >= 20 && n <= 1000) opt.max_width = (int)n;
        }
        lua_pop(L, 1);
    }
    DFormatResult r = d_format(sv_make(src, len), &opt);
    if (r.ok) {
        lua_pushlstring(L, str_cstr(&r.text), r.text.len);
    } else {
        lua_pushnil(L);
        lua_pushlstring(L, str_cstr(&r.error), r.error.len);
        if (r.error_line > 0) {
            lua_pushinteger(L, r.error_line);
        } else {
            lua_pushnil(L);
        }
    }
    const bool ok = r.ok;
    d_format_free(&r);
    return ok ? 1 : 3;
}
