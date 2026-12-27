#include "lua_bind_formatters.h"
#include "haskell_format.h"
#include "lauxlib.h"
#include "lua.h"

// mep.format_haskell(text[, width[, spec]]) -> the text formatted as Haskell, or nil plus an error message
//
// mep's own Haskell formatter (haskell_format.h), the builtin behind `gf` in
// a Haskell buffer: ormolu's style, which has no options -- `width` and
// `spec` are accepted like every builtin's and ignored. A file it refuses (a
// syntax error, CPP, anything its round-trip check rejects) returns nil, the
// reason and the 1-based line, and the buffer is left as it was.
int l_format_haskell(lua_State *L) {
    size_t len = 0;
    const char *src = luaL_checklstring(L, 1, &len);
    HaskellFormatResult r = haskell_format(sv_make(src, len));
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
    haskell_format_free(&r);
    return ok ? 1 : 3;
}
