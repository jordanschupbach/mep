#include "lua_bind_formatters.h"
#include "sql_format.h"
#include "lauxlib.h"
#include <string.h>
// mep.format_sql(text[, width[, spec]]) -> the text formatted as SQL, or nil plus an error message
//
// mep's own SQL formatter (sql_format.h), the builtin behind `gf` in a .sql
// buffer: SQLite's dialect, one clause per line, keywords upper case,
// lists broken one item per line when they do not fit in `width` (80 when
// nil). `spec` is the mep.format_languages entry: its `indent` (a number of
// spaces, or '\t') and `keyword_case` ('upper', or 'preserve' to leave
// keywords as written) override the defaults. On a script with a syntax
// error -- or a layout it cannot prove kept every token -- it returns nil,
// the reason and the 1-based line, and the caller leaves the buffer alone.
int l_format_sql(lua_State *L) {
    size_t len = 0;
    const char *src = luaL_checklstring(L, 1, &len);
    SqlFormatOptions opt = SQL_FORMAT_DEFAULTS;
    if (lua_type(L, 2) == LUA_TNUMBER) {
        const lua_Integer w = lua_tointeger(L, 2);
        if (w >= 20 && w <= 1000) opt.width = (int)(w);
    }
    if (lua_istable(L, 3)) {
        lua_getfield(L, 3, "indent");
        if (lua_type(L, -1) == LUA_TNUMBER) {
            const lua_Integer n = lua_tointeger(L, -1);
            if (n > 0 && n <= 16) opt.indent_width = (int)(n);
        } else if (lua_type(L, -1) == LUA_TSTRING && strcmp(lua_tostring(L, -1), "\t") == 0) {
            opt.use_tabs = true;
        }
        lua_pop(L, 1);
        lua_getfield(L, 3, "keyword_case");
        if (lua_type(L, -1) == LUA_TSTRING && strcmp(lua_tostring(L, -1), "preserve") == 0) {
            opt.upper_keywords = false;
        }
        lua_pop(L, 1);
    }
    SqlFormatResult r = sql_format(sv_make(src, len), opt);
    if (!r.ok) {
        lua_pushnil(L);
        lua_pushlstring(L, str_cstr(&r.error), r.error.len);
        if (r.error_line >= 0) {
            lua_pushinteger(L, r.error_line + 1);
        } else {
            lua_pushnil(L);
        }
        sql_format_result_free(&r);
        return 3;
    }
    lua_pushlstring(L, str_cstr(&r.text), r.text.len);
    sql_format_result_free(&r);
    return 1;
}
