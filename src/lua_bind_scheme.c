#include "lua_bind_formatters.h"
#include "scheme_format.h"
#include "indexed_lsp_text.h"
#include "lauxlib.h"

// mep.format_scheme(text[, width[, spec]]) -> the text formatted as Scheme, or nil plus an error message
//
// mep's own Scheme formatter (scheme_format.h), the builtin behind `gf` in a
// .scm/.ss/.sld/.sls/.sps buffer -- the indentation Emacs's scheme-mode
// gives, no Emacs. It never re-breaks lines, so `width` is unused; `spec` is
// the mep.format_languages entry, whose `indent` table ({['my-with'] = 1,
// ['my-let'] = 'let', ['my-def'] = 'defun', ['my-lambda'] = 'lambda'}, the
// operator names exact) adds or replaces `scheme-indent-function' specs. On a
// file that does not read, or a layout it cannot prove kept every token, it
// returns nil, the reason and the 1-based line.
/**
 * @brief Implements mep.format_scheme(text, width?, spec?).
 * @param L Lua state; arg 1 the text, arg 2 the column width (unused), arg 3 the format_languages entry.
 * @return Number of values pushed (1: the text; or 3: nil, a message and the line).
 */
int l_format_scheme(lua_State *L) {
    size_t len = 0;
    const char *src = luaL_checklstring(L, 1, &len);

    Arena arena = {0};
    ARRAY(SchemeIndentRule) rules = {0};
    if (lua_istable(L, 3)) {
        lua_getfield(L, 3, "indent");
        if (lua_istable(L, -1)) {
            lua_pushnil(L);
            while (lua_next(L, -2)) {
                int type = lua_type(L, -1);
                if (lua_type(L, -2) == LUA_TSTRING && (type == LUA_TNUMBER || type == LUA_TSTRING)) {
                    SchemeIndentRule rule = {.name = sv_from_cstr(lua_tostring(L, -2))};
                    if (type == LUA_TNUMBER) {
                        Str count = str_printf("%lld", (long long)lua_tointeger(L, -1));
                        rule.spec = indexed_take(&arena, &count);
                    } else
                        rule.spec = sv_from_cstr(lua_tostring(L, -1));
                    arena_push(&arena, &rules, rule);
                }
                lua_pop(L, 1);
            }
        }
        lua_pop(L, 1);
    }
    SchemeFormatResult r = scheme_format(sv_make(src, len), (SchemeFormatOptions){rules.items, rules.len});
    arena_free(&arena);
    if (!r.ok) {
        str_free(&r.text);
        lua_pushnil(L);
        lua_pushstring(L, r.error);
        if (r.error_line)
            lua_pushinteger(L, r.error_line);
        else
            lua_pushnil(L);
        return 3;
    }
    lua_pushlstring(L, str_cstr(&r.text), r.text.len);
    str_free(&r.text);
    return 1;
}
