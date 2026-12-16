#include "lua_bind_formatters.h"
#include "rust_format.h"
#include "lauxlib.h"
#include "lua.h"

// mep.format_rust(text[, width[, spec]]) -> the text formatted as Rust, or nil plus an error message
//
// mep's own Rust formatter (rust_format.h), the builtin behind `gf` in a
// Rust buffer. `spec` is the mep.format_languages entry: its `indent`
// (columns) is the formatter's option. In a .rs buffer the crate's edition
// and the nearest rustfmt.toml (max_width, tab_spaces, edition) apply, as
// they do for mep-rust-lsp's formatting. On failure it returns nil, the
// reason and the 1-based line.
int l_format_rust(lua_State *L) {
    size_t len = 0;
    const char *src = luaL_checklstring(L, 1, &len);
    RustFormatOptions opt = RUST_FORMAT_OPTIONS_DEFAULT;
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
    }
    // A .rs buffer: its crate's edition and rustfmt.toml (`spec.path`, else mep.filename()).
    // The path is copied: the Lua strings it came from are popped.
    Str path = {0};
    if (lua_istable(L, 3)) {
        lua_getfield(L, 3, "path");
        if (lua_type(L, -1) == LUA_TSTRING) {
            size_t n = 0;
            const char *p = lua_tolstring(L, -1, &n);
            str_append(&path, sv_make(p, n));
        }
        lua_pop(L, 1);
    }
    if (path.len == 0) {
        if (lua_getglobal(L, "mep") == LUA_TTABLE) {
            lua_getfield(L, -1, "filename");
            if (lua_isfunction(L, -1) && lua_pcall(L, 0, 1, 0) == LUA_OK && lua_type(L, -1) == LUA_TSTRING) {
                size_t n = 0;
                const char *p = lua_tolstring(L, -1, &n);
                str_append(&path, sv_make(p, n));
            }
            lua_pop(L, 1);
        }
        lua_pop(L, 1);
    }
    StrView text = sv_make(src, len);
    if (path.len > 3 && sv_ends_with(str_view(&path), SV_LIT(".rs")))
        opt = rust_format_options_for(str_view(&path), sv_sub(text, 0, len < 4096 ? len : 4096), opt);
    str_free(&path);
    RustFormatResult r = rust_format(text, &opt);
    if (r.ok) {
        lua_pushlstring(L, str_cstr(&r.text), r.text.len);
    } else {
        lua_pushnil(L);
        lua_pushlstring(L, str_cstr(&r.error), r.error.len);
        if (r.error_line > 0) lua_pushinteger(L, r.error_line);
        else lua_pushnil(L);
    }
    const bool ok = r.ok;
    rust_format_result_free(&r);
    return ok ? 1 : 3;
}
