#include "lua_bind_formatters.h"
#include "csharp_format.h"
#include "lauxlib.h"

// mep.format_csharp(text[, width[, spec]]) -> the text formatted as C#, or nil plus an error message
//
// mep's own C# formatter (csharp_format.h), the builtin behind `gf` in a .cs
// buffer -- a port of Roslyn's formatting engine, so `dotnet format
// whitespace`'s layout with its default options, no .NET. `width` is
// ignored: Roslyn's formatter fixes whitespace and indentation and never
// re-wraps a line. `spec` is the mep.format_languages entry, whose `indent`
// (columns, default 4) and `tabs` (true: indent with tabs, `indent`
// columns wide) are dotnet format's indent_size / indent_style. On a file
// it cannot lay out without changing it returns nil, the reason and the
// 1-based line, and the caller leaves the buffer alone.
int l_format_csharp(lua_State *L) {
    size_t len = 0;
    const char *src = luaL_checklstring(L, 1, &len);
    CsFormatOptions opt = {.verify = true};
    if (lua_istable(L, 3)) {
        lua_getfield(L, 3, "indent");
        if (lua_type(L, -1) == LUA_TNUMBER) {
            const lua_Integer n = lua_tointeger(L, -1);
            if (n > 0 && n <= 16) opt.indent_size = opt.tab_size = (int)n;
        }
        lua_pop(L, 1);
        lua_getfield(L, 3, "tabs");
        if (lua_isboolean(L, -1)) opt.use_tabs = lua_toboolean(L, -1) != 0;
        lua_pop(L, 1);
    }
    CsFormatResult result;
    bool ok = cs_format_source(sv_make(src, len), &opt, &result);
    if (ok) {
        lua_pushlstring(L, str_cstr(&result.text), result.text.len);
    } else {
        lua_pushnil(L);
        lua_pushstring(L, result.error);
        if (result.error_line > 0)
            lua_pushinteger(L, result.error_line);
        else
            lua_pushnil(L);
    }
    str_free(&result.text);
    return ok ? 1 : 3;
}
