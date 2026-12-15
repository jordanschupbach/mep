// Optional formatter engines. The editor and Lua host are shared C code.
#include "lua_bind_cxx.h"
#include "bash_format.h"
#include "sql_format.h"
#include "scheme_format.h"
#include "rust_format.h"
#include "crystal_format.h"
#include "csharp_format.h"

extern "C" {
#include "lauxlib.h"
#include "lua.h"
}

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
    bashfmt::Options opt;
    if (lua_istable(L, 3)) {
        lua_getfield(L, 3, "indent");
        if (lua_type(L, -1) == LUA_TNUMBER) {
            const lua_Integer n = lua_tointeger(L, -1);
            if (n > 0 && n <= 16) opt.indent = std::string(static_cast<size_t>(n), ' ');
        } else if (lua_type(L, -1) == LUA_TSTRING) {
            opt.indent = lua_tostring(L, -1);
        }
        lua_pop(L, 1);
        lua_getfield(L, 3, "case_indent");
        if (lua_isboolean(L, -1)) opt.case_indent = lua_toboolean(L, -1) ? 1 : 0;
        lua_pop(L, 1);
    }
    const bashfmt::Result r = bashfmt::Format(std::string_view(src, len), opt);
    if (!r.ok) {
        lua_pushnil(L);
        lua_pushlstring(L, r.error.data(), r.error.size());
        if (r.error_line > 0) {
            lua_pushinteger(L, r.error_line);
        } else {
            lua_pushnil(L);
        }
        return 3;
    }
    lua_pushlstring(L, r.text.data(), r.text.size());
    return 1;
}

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
    sqlfmt::Options opt;
    if (lua_type(L, 2) == LUA_TNUMBER) {
        const lua_Integer w = lua_tointeger(L, 2);
        if (w >= 20 && w <= 1000) opt.width = static_cast<int>(w);
    }
    if (lua_istable(L, 3)) {
        lua_getfield(L, 3, "indent");
        if (lua_type(L, -1) == LUA_TNUMBER) {
            const lua_Integer n = lua_tointeger(L, -1);
            if (n > 0 && n <= 16) opt.indent_width = static_cast<int>(n);
        } else if (lua_type(L, -1) == LUA_TSTRING && std::string(lua_tostring(L, -1)) == "\t") {
            opt.use_tabs = true;
        }
        lua_pop(L, 1);
        lua_getfield(L, 3, "keyword_case");
        if (lua_type(L, -1) == LUA_TSTRING && std::string(lua_tostring(L, -1)) == "preserve") {
            opt.upper_keywords = false;
        }
        lua_pop(L, 1);
    }
    const sqlfmt::Result r = sqlfmt::Format(std::string(src, len), opt);
    if (!r.ok) {
        lua_pushnil(L);
        lua_pushlstring(L, r.error.data(), r.error.size());
        if (r.error_line >= 0) {
            lua_pushinteger(L, r.error_line + 1);
        } else {
            lua_pushnil(L);
        }
        return 3;
    }
    lua_pushlstring(L, r.text.data(), r.text.size());
    return 1;
}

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
    schemefmt::Options opt;
    if (lua_istable(L, 3)) {
        lua_getfield(L, 3, "indent");
        if (lua_istable(L, -1)) {
            lua_pushnil(L);
            while (lua_next(L, -2) != 0) {
                if (lua_type(L, -2) == LUA_TSTRING) {
                    const std::string name = lua_tostring(L, -2);
                    if (lua_type(L, -1) == LUA_TNUMBER) {
                        opt.indent[name] = std::to_string(lua_tointeger(L, -1));
                    } else if (lua_type(L, -1) == LUA_TSTRING) {
                        opt.indent[name] = lua_tostring(L, -1);
                    }
                }
                lua_pop(L, 1);
            }
        }
        lua_pop(L, 1);
    }
    const schemefmt::Result r = schemefmt::Format(std::string_view(src, len), opt);
    if (!r.ok) {
        lua_pushnil(L);
        lua_pushlstring(L, r.error.data(), r.error.size());
        if (r.error_line > 0) {
            lua_pushinteger(L, r.error_line);
        } else {
            lua_pushnil(L);
        }
        return 3;
    }
    lua_pushlstring(L, r.text.data(), r.text.size());
    return 1;
}

// mep.format_rust(text[, width[, spec]]) -> the text formatted as Rust, or nil plus an error message
//
// mep's own Rust formatter (rust_format.h), the builtin behind `gf` in a
// Rust buffer. `spec` is the mep.format_languages entry: its `indent`
// (columns) is the formatter's option. In a .rs buffer the crate's edition
// and the nearest rustfmt.toml (max_width, tab_spaces, edition) apply, as
// they do for mep-rust-lsp's formatting. On failure it returns nil, the
// reason and the 1-based line.
/**
 * @brief Implements mep.format_rust(text, width?, spec?).
 * @param L Lua state; arg 1 the text, arg 2 the column width, arg 3 the format_languages entry.
 * @return Number of values pushed (1: the text; or 3: nil, a message and the line).
 */
int l_format_rust(lua_State *L) {
    size_t len = 0;
    const char *src = luaL_checklstring(L, 1, &len);
    rustfmt::Options opt;
    if (lua_type(L, 2) == LUA_TNUMBER) {
        const lua_Integer w = lua_tointeger(L, 2);
        if (w >= 20 && w <= 1000) opt.width = static_cast<int>(w);
    }
    if (lua_istable(L, 3)) {
        lua_getfield(L, 3, "indent");
        if (lua_type(L, -1) == LUA_TNUMBER) {
            const lua_Integer n = lua_tointeger(L, -1);
            if (n > 0 && n <= 16) opt.indent = static_cast<int>(n);
        }
        lua_pop(L, 1);
    }
    // A .rs buffer: its crate's edition and rustfmt.toml (`spec.path`, else mep.filename()).
    std::string path;
    if (lua_istable(L, 3)) {
        lua_getfield(L, 3, "path");
        if (lua_type(L, -1) == LUA_TSTRING) path = lua_tostring(L, -1);
        lua_pop(L, 1);
    }
    if (path.empty()) {
        if (lua_getglobal(L, "mep") == LUA_TTABLE) {
            lua_getfield(L, -1, "filename");
            if (lua_isfunction(L, -1) && lua_pcall(L, 0, 1, 0) == LUA_OK && lua_type(L, -1) == LUA_TSTRING)
                path = lua_tostring(L, -1);
            lua_pop(L, 1);
        }
        lua_pop(L, 1);
    }
    if (path.size() > 3 && path.compare(path.size() - 3, 3, ".rs") == 0)
        opt = rustfmt::OptionsFor(path, std::string_view(src, len).substr(0, 4096), opt);
    const rustfmt::Result r = rustfmt::Format(std::string_view(src, len), opt);
    if (!r.ok) {
        lua_pushnil(L);
        lua_pushlstring(L, r.error.data(), r.error.size());
        if (r.error_line > 0) {
            lua_pushinteger(L, r.error_line);
        } else {
            lua_pushnil(L);
        }
        return 3;
    }
    lua_pushlstring(L, r.text.data(), r.text.size());
    return 1;
}

// mep.format_crystal(text) -> the text formatted as Crystal, or nil plus an error message
//
// mep's own Crystal formatter (crystal_format.h), the builtin behind `gf`
// in a .cr buffer -- a port of `crystal tool format`, no crystal binary.
// Crystal's formatter has no options and no line width. On a file that
// does not parse (the compiler's own syntax error), or a result it cannot
// prove is the same program, it returns nil, the reason and the 1-based line.
int l_format_crystal(lua_State *L) {
    size_t len = 0;
    const char *src = luaL_checklstring(L, 1, &len);
    const crfmt::Result r = crfmt::Format(std::string_view(src, len));
    if (!r.ok) {
        lua_pushnil(L);
        lua_pushlstring(L, r.error.data(), r.error.size());
        if (r.error_line > 0) {
            lua_pushinteger(L, r.error_line);
        } else {
            lua_pushnil(L);
        }
        return 3;
    }
    lua_pushlstring(L, r.text.data(), r.text.size());
    return 1;
}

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
    csfmt::Options opt;
    if (lua_istable(L, 3)) {
        lua_getfield(L, 3, "indent");
        if (lua_type(L, -1) == LUA_TNUMBER) {
            const lua_Integer n = lua_tointeger(L, -1);
            if (n > 0 && n <= 16) opt.indent_size = opt.tab_size = static_cast<int>(n);
        }
        lua_pop(L, 1);
        lua_getfield(L, 3, "tabs");
        if (lua_isboolean(L, -1)) opt.use_tabs = lua_toboolean(L, -1) != 0;
        lua_pop(L, 1);
    }
    const csfmt::Result r = csfmt::Format(std::string_view(src, len), opt);
    if (!r.ok) {
        lua_pushnil(L);
        lua_pushlstring(L, r.error.data(), r.error.size());
        if (r.error_line > 0) {
            lua_pushinteger(L, r.error_line);
        } else {
            lua_pushnil(L);
        }
        return 3;
    }
    lua_pushlstring(L, r.text.data(), r.text.size());
    return 1;
}
