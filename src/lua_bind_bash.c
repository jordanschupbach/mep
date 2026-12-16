#include "lua_bind_formatters.h"
#include "bash_format.h"
#include "lauxlib.h"

// mep.format_bash(text[, width[, spec]]) -> the text formatted as Bash, or nil plus an error message
//
// mep's own Bash formatter (bash_format.h), the builtin behind `gf` in a
// .sh/.bash buffer -- shfmt's layout, no shfmt. Bash has no line width to
// wrap at, so `width` is unused; `spec` is the mep.format_languages entry,
// whose `indent` ('\t', or a number of spaces) forces the indent unit and
// whose `case_indent` (true/false) forces whether case patterns go a level
// in -- both are otherwise read off the file. On a script it cannot parse,
// or cannot lay out without changing, it returns nil, the reason and the
// 1-based line, and the caller leaves the buffer alone.
int l_format_bash(lua_State *L) {
    size_t len = 0;
    const char *src = luaL_checklstring(L, 1, &len);
    BashFormatOptions opt = {.default_indent = SV_LIT("\t"), .case_indent = -1};
    if (lua_istable(L, 3)) {
        lua_getfield(L, 3, "indent");
        if (lua_type(L, -1) == LUA_TNUMBER) {
            const lua_Integer n = lua_tointeger(L, -1);
            if (n > 0 && n <= 16) opt.indent = sv_make("                ", (size_t)n);
        } else if (lua_type(L, -1) == LUA_TSTRING) {
            opt.indent = sv_from_cstr(lua_tostring(L, -1));
        }
        lua_pop(L, 1);
        lua_getfield(L, 3, "case_indent");
        if (lua_isboolean(L, -1)) opt.case_indent = lua_toboolean(L, -1) ? 1 : 0;
        lua_pop(L, 1);
    }
    BashFormatResult r = bash_format_script(sv_make(src, len), &opt);
    if (!r.ok) {
        lua_pushnil(L);
        lua_pushlstring(L, str_cstr(&r.error), r.error.len);
        if (r.error_line > 0) {
            lua_pushinteger(L, r.error_line);
        } else {
            lua_pushnil(L);
        }
        bash_format_result_free(&r);
        return 3;
    }
    lua_pushlstring(L, str_cstr(&r.text), r.text.len);
    bash_format_result_free(&r);
    return 1;
}
