// mep.format_<lang>(text[, width[, spec]]) for the formatters with a C API.
// Each returns the formatted text, or nil, the error and its 1-based line
// (nil when not tied to a line).

#include "lua_bind_format.h"

#include "apl_format.h"
#include "cobol_format.h"
#include "cpp_format.h"
#include "fish_format.h"
#include "fortran_format.h"
#include "gap_format.h"
#include "go_format.h"
#include "java_format.h"
#include "js_format.h"
#include "julia_format.h"
#include "kotlin_format.h"
#include "lua_format.h"
#include "m_dialect.h"
#include "maxima_format_c.h"
#include "nim_format.h"
#include "nix_format.h"
#include "ocaml_format_core.h"
#include "octave_format.h"
#include "python_format.h"
#include "r_format.h"
#include "ruby_format.h"
#include "swift_format.h"
#include "tcl_format.h"
#include "c_format.h"
#include "clojure_format.h"
#include "editor_state.h"
#include "lisp_format.h"
#include "lua_env.h"
#include "mepml_format.h"
#include "pascal_format.h"
#include "perl_format.h"
#include "php_format.h"
#include "pl_dialect.h"
#include "vb_format.h"
#include "zig_format_driver.h"
#include "base/mem.h"
#include "base/sort.h"

#include "lauxlib.h"
#include "lua.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// The success / failure returns; `error_line` <= 0 pushes nil.
static int push_result(lua_State *L, bool ok, const Str *text, const Str *error, int error_line) {
    if (!ok) {
        lua_pushnil(L);
        lua_pushlstring(L, str_cstr(error), error->len);
        if (error_line > 0) {
            lua_pushinteger(L, error_line);
        } else {
            lua_pushnil(L);
        }
        return 3;
    }
    lua_pushlstring(L, str_cstr(text), text->len);
    return 1;
}

// Argument 2: a width in 20..1000 replaces `*width`.
static void read_width(lua_State *L, int *width) {
    if (lua_type(L, 2) == LUA_TNUMBER) {
        const lua_Integer w = lua_tointeger(L, 2);
        if (w >= 20 && w <= 1000) *width = (int)w;
    }
}

// spec.indent (1..16) on the table on top of the stack replaces `*indent`.
static void read_indent_field(lua_State *L, int *indent) {
    lua_getfield(L, -1, "indent");
    if (lua_type(L, -1) == LUA_TNUMBER) {
        const lua_Integer n = lua_tointeger(L, -1);
        if (n > 0 && n <= 16) *indent = (int)n;
    }
    lua_pop(L, 1);
}

// Argument 3, when a table: its indent.
static void read_indent(lua_State *L, int *indent) {
    if (lua_istable(L, 3)) {
        lua_pushvalue(L, 3);
        read_indent_field(L, indent);
        lua_pop(L, 1);
    }
}

// spec.<name> when a boolean replaces `*value`.
static void read_bool_field(lua_State *L, const char *name, bool *value) {
    lua_getfield(L, -1, name);
    if (lua_isboolean(L, -1)) *value = lua_toboolean(L, -1) != 0;
    lua_pop(L, 1);
}

// mep.format_python(text[, width]) -> formatted, nil | nil, error, line
//
// mep's in-house Python formatter (python_format.h), the built-in behind
// `gf` in a .py buffer and inside an org `#+begin_src python` block. Nothing
// is spawned and nothing needs to be installed -- the whole formatter is
// compiled in, which is the point of TODO.org's "entirely inhouse".
//
// The two-value error return is what the Lua side keys off: a formatter that
// cannot prove it preserved the code returns nil plus a message rather than
// text, and the caller must leave the buffer alone. `line` is the 1-based
// source line to put the cursor on, or nil when the failure is not tied to
// one.
/**
 * @brief Implements mep.format_python(text[, width]): formats Python with
 * mep's own in-house formatter, or returns nil plus a reason.
 * @param L Lua state; arg 1 is the source text, arg 2 an optional line width.
 * @return Number of values pushed (1: the formatted text; 3 on failure:
 * nil, the message, and the 1-based source line or nil).
 */
int l_format_python(lua_State *L) {
    size_t len = 0;
    const char *src = luaL_checklstring(L, 1, &len);
    PythonFormatOptions opts = python_format_defaults();
    if (!lua_isnoneornil(L, 2)) {
        lua_Integer w = luaL_checkinteger(L, 2);
        if (w > 0) opts.line_length = (int)w;
    }
    PythonFormatResult r = python_format(sv_make(src, len), opts);
    const int n = push_result(L, r.ok, &r.text, &r.error, r.error_line);
    python_format_result_free(&r);
    return n;
}

// mep.format_cpp(text[, width]) -> formatted, nil | nil, error, line
//
// mep's in-house C++ formatter (cpp_format.h), the built-in behind `gf` in a
// .cpp/.h buffer and inside an org `#+begin_src cpp` block. Nothing is spawned
// and nothing needs to be installed -- no clang-format, no LLVM -- which is
// the point of TODO.org's "entirely inhouse".
//
// Same two-value error contract as mep.format_python: a formatter that cannot
// prove it preserved the code returns nil plus a message rather than text, and
// the caller must leave the buffer alone. For C++ that check is exact, because
// the formatter only ever moves whitespace: the output is re-lexed and its
// token stream compared against the input's, spelling for spelling.
/**
 * @brief Implements mep.format_cpp(text[, width]): formats C++ with mep's own
 * in-house formatter, or returns nil plus a reason.
 * @param L Lua state; arg 1 is the source text, arg 2 an optional line width.
 * @return Number of values pushed (1: the formatted text; 3 on failure:
 * nil, the message, and the 1-based source line or nil).
 */
int l_format_cpp(lua_State *L) {
    size_t len = 0;
    const char *src = luaL_checklstring(L, 1, &len);
    CppFormatOptions opts = CPP_FORMAT_OPTIONS_DEFAULT;
    if (!lua_isnoneornil(L, 2)) {
        lua_Integer w = luaL_checkinteger(L, 2);
        if (w > 0) opts.column_limit = (int)w;
    }
    CppFormatResult r = cpp_format(sv_make(src, len), opts);
    const int n = push_result(L, r.ok, &r.text, &r.error, r.error_line);
    str_free(&r.text);
    str_free(&r.error);
    return n;
}

// mep.format_r(text[, width]) -> the text formatted as R, or nil plus an error message
//
// mep's own R formatter (r_format.h), the builtin behind `gf` in an R
// buffer and in an org `#+begin_src R` block -- no `air`/`styler`/R
// installation involved, and no subprocess, so unlike every other
// mep.format_languages entry this one answers synchronously. On a file
// it cannot parse it returns nil plus a message and the 1-indexed line,
// and the caller leaves the buffer alone.
int l_format_r(lua_State *L) {
    size_t len = 0;
    const char *src = luaL_checklstring(L, 1, &len);
    RFFormatOptions opt = {80, 2};
    if (!lua_isnoneornil(L, 2)) opt.width = (int)luaL_checkinteger(L, 2);
    RFFormatResult r = r_format(sv_make(src, len), &opt);
    int n;
    if (!r.ok) {
        lua_pushnil(L);
        lua_pushlstring(L, str_cstr(&r.error), r.error.len);
        lua_pushinteger(L, r.error_line);
        n = 3;
    } else {
        lua_pushlstring(L, str_cstr(&r.text), r.text.len);
        n = 1;
    }
    str_free(&r.text);
    str_free(&r.error);
    return n;
}

// mep.format_maxima(text[, width]) -> the text formatted as Maxima, or nil plus an error message
//
// mep's own Maxima formatter (maxima_format_c.h), the builtin behind `gf`
// in a `.mac` buffer and in an org `#+begin_src maxima` block -- no
// Maxima installation involved, and no subprocess, so like the R one
// above it answers synchronously. On a file it cannot read it returns
// nil plus a message and the 1-indexed line, and the caller leaves the
// buffer alone.
int l_format_maxima(lua_State *L) {
    size_t len = 0;
    const char *src = luaL_checklstring(L, 1, &len);
    MxFormatOptions options = {80, 2};
    if (!lua_isnoneornil(L, 2)) options.width = (int)luaL_checkinteger(L, 2);
    MxFormatResult formatted;
    memset(&formatted, 0, sizeof formatted);
    mx_format(sv_make(src, len), &options, &formatted);
    int n;
    if (!formatted.ok) {
        lua_pushnil(L);
        lua_pushlstring(L, formatted.error.ptr ? formatted.error.ptr : "", formatted.error.len);
        lua_pushinteger(L, formatted.error_line);
        n = 3;
    } else {
        lua_pushlstring(L, formatted.text.ptr ? formatted.text.ptr : "", formatted.text.len);
        n = 1;
    }
    mx_format_result_free(&formatted);
    return n;
}

// mep.format_nix(text[, width[, spec]]) -> the text formatted as Nix, or nil plus an error message
//
// mep's own Nix formatter (nix_format.h), the builtin behind `gf` in a .nix
// buffer -- a port of nixfmt, so the official Nix style nixpkgs is
// formatted with, no nixfmt binary. `width` defaults to 100, nixfmt's.
// `spec` is the mep.format_languages entry: its `indent` (columns, default
// 2) and `strict` (true: nixfmt --strict, the layout no longer follows the
// input's line breaks) are nixfmt's options. On a file that does not parse,
// or a result it cannot prove is the same program with the same comments,
// it returns nil, the reason and the 1-based line.
/**
 * @brief Implements mep.format_nix(text, width?, spec?): formats Nix source the way nixfmt does.
 * @param L Lua state; arg 1 the text, arg 2 the column width (default 100), arg 3 the format_languages entry.
 * @return Number of values pushed (1: the text; or 3: nil, a message and the line).
 */
int l_format_nix(lua_State *L) {
    size_t len = 0;
    const char *src = luaL_checklstring(L, 1, &len);
    NixFmtOptions opt = nixfmt_default_options();
    read_width(L, &opt.width);
    if (lua_istable(L, 3)) {
        lua_pushvalue(L, 3);
        read_indent_field(L, &opt.indent);
        read_bool_field(L, "strict", &opt.strict);
        lua_pop(L, 1);
    }
    NixFmtResult r = nixfmt_format(sv_make(src, len), opt);
    const int n = push_result(L, r.ok, &r.text, &r.error, r.error_line);
    nixfmt_result_free(&r);
    return n;
}

// mep.format_ocaml(text[, width[, spec]]) -> the text formatted as OCaml, or nil plus an error message
//
// mep's own OCaml formatter (ocaml_format_core.h), the builtin behind `gf` in a
// OCaml buffer. `spec` is the mep.format_languages entry: its `indent`
// (columns) is the formatter's option. On failure it returns nil, the reason
// and the 1-based line. Generated by tools/new_language.py.
/**
 * @brief Implements mep.format_ocaml(text, width?, spec?).
 * @param L Lua state; arg 1 the text, arg 2 the column width, arg 3 the format_languages entry.
 * @return Number of values pushed (1: the text; or 3: nil, a message and the line).
 */
int l_format_ocaml(lua_State *L) {
    size_t len = 0;
    const char *src = luaL_checklstring(L, 1, &len);
    int width = OCAML_FORMAT_DEFAULT_WIDTH;
    int indent = OCAML_FORMAT_DEFAULT_INDENT;
    read_width(L, &width);
    read_indent(L, &indent);
    OcamlFormatResult r = ocaml_format(sv_make(src, len), width, indent, true);
    const int n = push_result(L, r.ok, &r.text, &r.error, r.error_line);
    ocaml_format_result_free(&r);
    return n;
}

// mep.format_apl(text[, width[, spec]]) -> the text formatted as APL, or nil plus an error message
//
// mep's own APL formatter (apl_format.h), the builtin behind `gf` in a
// APL buffer. `spec` is the mep.format_languages entry: its `indent`
// (columns) is the formatter's option. On failure it returns nil, the reason
// and the 1-based line. Generated by tools/new_language.py.
/**
 * @brief Implements mep.format_apl(text, width?, spec?).
 * @param L Lua state; arg 1 the text, arg 2 the column width, arg 3 the format_languages entry.
 * @return Number of values pushed (1: the text; or 3: nil, a message and the line).
 */
int l_format_apl(lua_State *L) {
    size_t len = 0;
    const char *src = luaL_checklstring(L, 1, &len);
    AplFormatOptions opt = {100, 4};
    read_width(L, &opt.width);
    read_indent(L, &opt.indent);
    AplFormatResult r = apl_format(sv_make(src, len), &opt);
    const int n = push_result(L, r.ok, &r.text, &r.error, r.error_line);
    apl_format_result_free(&r);
    return n;
}

// mep.format_ruby(text[, width[, spec]]) -> the text formatted as Ruby, or nil plus an error message
//
// mep's own Ruby formatter (ruby_format.h), the builtin behind `gf` in a
// Ruby buffer. `spec` is the mep.format_languages entry: its `indent`
// (columns) is the formatter's option. On failure it returns nil, the reason
// and the 1-based line. Generated by tools/new_language.py.
/**
 * @brief Implements mep.format_ruby(text, width?, spec?).
 * @param L Lua state; arg 1 the text, arg 2 the column width, arg 3 the format_languages entry.
 * @return Number of values pushed (1: the text; or 3: nil, a message and the line).
 */
int l_format_ruby(lua_State *L) {
    size_t len = 0;
    const char *src = luaL_checklstring(L, 1, &len);
    RubyFormatOptions opt = {100, 2};
    read_width(L, &opt.width);
    read_indent(L, &opt.indent);
    RubyFormatResult r = ruby_format(sv_make(src, len), &opt);
    const int n = push_result(L, r.ok, &r.text, &r.error, r.error_line);
    str_free(&r.text);
    str_free(&r.error);
    return n;
}

// mep.format_nim(text[, width[, spec]]) -> the text formatted as Nim, or nil plus an error message
//
// mep's own Nim formatter (nim_format.h), the builtin behind `gf` in a
// Nim buffer. `spec` is the mep.format_languages entry: its `indent`
// (columns) is the formatter's option. On failure it returns nil, the reason
// and the 1-based line. Generated by tools/new_language.py.
/**
 * @brief Implements mep.format_nim(text, width?, spec?).
 * @param L Lua state; arg 1 the text, arg 2 the column width, arg 3 the format_languages entry.
 * @return Number of values pushed (1: the text; or 3: nil, a message and the line).
 */
int l_format_nim(lua_State *L) {
    size_t len = 0;
    const char *src = luaL_checklstring(L, 1, &len);
    NimFormatOptions opt = nim_format_defaults();
    read_width(L, &opt.width);
    read_indent(L, &opt.indent);
    const NimFormatResult r = nim_format(sv_make(src, len), opt);
    if (!r.ok) {
        lua_pushnil(L);
        lua_pushlstring(L, r.error.ptr ? r.error.ptr : "", r.error.len);
        if (r.error_line > 0) {
            lua_pushinteger(L, r.error_line);
        } else {
            lua_pushnil(L);
        }
        return 3;
    }
    lua_pushlstring(L, r.text.ptr ? r.text.ptr : "", r.text.len);
    return 1;
}

// mep.format_java(text[, width[, spec]]) -> the text formatted as Java, or nil plus an error message
//
// mep's own Java formatter (java_format.h), the builtin behind `gf` in a
// Java buffer. `spec` is the mep.format_languages entry: its `indent`
// (columns) is the formatter's option. On failure it returns nil, the reason
// and the 1-based line. Generated by tools/new_language.py.
/**
 * @brief Implements mep.format_java(text, width?, spec?).
 * @param L Lua state; arg 1 the text, arg 2 the column width, arg 3 the format_languages entry.
 * @return Number of values pushed (1: the text; or 3: nil, a message and the line).
 */
int l_format_java(lua_State *L) {
    size_t len = 0;
    const char *src = luaL_checklstring(L, 1, &len);
    JavaFormatOptions opt = {100, 4};
    read_width(L, &opt.width);
    read_indent(L, &opt.indent);
    JavaFormatResult r = java_format(sv_make(src, len), &opt);
    const int n = push_result(L, r.ok, &r.text, &r.error, r.error_line);
    java_format_free(&r);
    return n;
}

// mep.format_kotlin(text[, width[, spec]]) -> the text formatted as Kotlin, or nil plus an error message
//
// mep's own Kotlin formatter (kotlin_format.h), the builtin behind `gf` in a
// Kotlin buffer. `spec` is the mep.format_languages entry: its `indent`
// (columns) is the formatter's option. On failure it returns nil, the reason
// and the 1-based line. Generated by tools/new_language.py.
/**
 * @brief Implements mep.format_kotlin(text, width?, spec?).
 * @param L Lua state; arg 1 the text, arg 2 the column width, arg 3 the format_languages entry.
 * @return Number of values pushed (1: the text; or 3: nil, a message and the line).
 */
int l_format_kotlin(lua_State *L) {
    size_t len = 0;
    const char *src = luaL_checklstring(L, 1, &len);
    KotlinFormatOptions opt = {100, 4};
    read_width(L, &opt.width);
    read_indent(L, &opt.indent);
    KotlinFormatResult r = kotlin_format(sv_make(src, len), &opt);
    const int n = push_result(L, r.ok, &r.text, &r.error, r.error_line);
    kotlin_format_free(&r);
    return n;
}

// mep.format_go(text[, width[, spec]]) -> the text formatted as Go, or nil plus an error message
//
// mep's own Go formatter (go_format.h), the builtin behind `gf` in a
// Go buffer. `spec` is the mep.format_languages entry: its `indent`
// (columns) is the formatter's option. On failure it returns nil, the reason
// and the 1-based line. Generated by tools/new_language.py.
/**
 * @brief Implements mep.format_go(text, width?, spec?).
 * @param L Lua state; arg 1 the text, arg 2 the column width, arg 3 the format_languages entry.
 * @return Number of values pushed (1: the text; or 3: nil, a message and the line).
 */
int l_format_go(lua_State *L) {
    size_t len = 0;
    const char *src = luaL_checklstring(L, 1, &len);
    // gofmt has no width or indent setting; the spec is still read, as it was.
    int width = 100, indent = 4;
    read_width(L, &width);
    read_indent(L, &indent);
    GoFormatResult r;
    memset(&r, 0, sizeof r);
    go_format(sv_make(src, len), &r);
    const int n = push_result(L, r.ok, &r.text, &r.error, r.error_line);
    go_format_result_free(&r);
    return n;
}

// mep.format_julia(text[, width[, spec]]) -> the text formatted as Julia, or nil plus an error message
//
// mep's own Julia formatter (julia_format.h, a port of Runic.jl), the
// builtin behind `gf` in a .jl buffer. Runic has no options: `width` and
// the spec are accepted for the common signature and ignored. On failure it
// returns nil, the reason and the 1-based line.
/**
 * @brief Implements mep.format_julia(text, width?, spec?): mep's Julia formatter (Runic's layout).
 * @param L Lua state; arg 1 the text, arg 2 the column width, arg 3 the format_languages entry.
 * @return Number of values pushed (1: the text; or 3: nil, a message and the line).
 */
int l_format_julia(lua_State *L) {
    size_t len = 0;
    const char *src = luaL_checklstring(L, 1, &len);
    JuliaFormatResult r;
    memset(&r, 0, sizeof r);
    julia_format(sv_make(src, len), NULL, &r);
    const int n = push_result(L, r.ok, &r.text, &r.error, r.error_line);
    julia_format_free(&r);
    return n;
}

// mep.format_fish(text[, width[, spec]]) -> the text formatted as Fish, or nil plus an error message
//
// mep's own Fish formatter (fish_format.h), the builtin behind `gf` in a
// .fish buffer: fish_indent's layout, byte for byte, with no fish install.
// fish_indent never breaks long lines, so `width` is accepted and unused;
// `spec.indent` (columns per level, default 4) is the only option. On a
// result that would not read back as the same words and comments it returns
// nil, the reason and the 1-based line.
/**
 * @brief Implements mep.format_fish(text, width?, spec?): formats Fish source the way fish_indent does.
 * @param L Lua state; arg 1 the text, arg 2 the column width (unused), arg 3 the format_languages entry.
 * @return Number of values pushed (1: the text; or 3: nil, a message and the line).
 */
int l_format_fish(lua_State *L) {
    size_t len = 0;
    const char *src = luaL_checklstring(L, 1, &len);
    int width = 100, indent = 4;  // fish_indent has no width
    read_width(L, &width);
    read_indent(L, &indent);
    FishFormatResult r = fish_format(sv_make(src, len), indent);
    const int n = push_result(L, r.ok, &r.text, &r.error, r.error_line);
    fish_format_result_free(&r);
    return n;
}

// mep.format_fortran(text[, width[, spec]]) -> the text formatted as Fortran, or nil plus an error message
//
// mep's own Fortran formatter (fortran_format.h), the builtin behind `gf` in
// a free-form Fortran buffer: fprettify 0.3.7's layout at its defaults, byte
// for byte, with no Python install. Like fprettify it never re-wraps; `width`
// is fprettify's --line-length (default 132), `spec.indent` its --indent
// (default 3). Fixed-form source, input that is not UTF-8 and any result
// whose tokens differ from the input's are refused: nil, the reason and the
// 1-based line.
/**
 * @brief Implements mep.format_fortran(text, width?, spec?): formats free-form Fortran the way fprettify does.
 * @param L Lua state; arg 1 the text, arg 2 the line length, arg 3 the format_languages entry.
 * @return Number of values pushed (1: the text; or 3: nil, a message and the line).
 */
int l_format_fortran(lua_State *L) {
    size_t len = 0;
    const char *src = luaL_checklstring(L, 1, &len);
    FortranFormatOptions opt = {132, 3, false};
    if (lua_type(L, 2) == LUA_TNUMBER) {
        const lua_Integer w = lua_tointeger(L, 2);
        if (w >= 20 && w <= 1024) opt.width = (int)w;
    }
    if (lua_istable(L, 3)) {
        lua_pushvalue(L, 3);
        read_indent_field(L, &opt.indent);
        lua_getfield(L, -1, "fixed_form");
        if (lua_toboolean(L, -1)) opt.fixed_form = true;
        lua_pop(L, 2);
    }
    FortranFormatResult r = fortran_format(sv_make(src, len), &opt);
    const int n = push_result(L, r.ok, &r.text, &r.error, r.error_line);
    fortran_format_result_free(&r);
    return n;
}

// mep.format_cobol(text[, width[, spec]]) -> the text formatted as COBOL, or nil plus an error message
//
// mep's own COBOL formatter (cobol_format.h), the builtin behind `gf` in a
// COBOL buffer: re-indents fixed or free format (Area A / Area B, nested
// scopes, data levels) and changes nothing else. `width` is ignored (fixed
// format ends at column 72); `spec.indent` is the columns per level
// (default 4), `spec.align_pic = false` leaves PICTURE clauses where they
// are. A file whose reference format is unclear, or a result that would
// change the code, is refused: nil, the reason and the 1-based line.
/**
 * @brief Implements mep.format_cobol(text, width?, spec?): re-indents COBOL source.
 * @param L Lua state; arg 1 the text, arg 2 the line length (unused), arg 3 the format_languages entry.
 * @return Number of values pushed (1: the text; or 3: nil, a message and the line).
 */
int l_format_cobol(lua_State *L) {
    size_t len = 0;
    const char *src = luaL_checklstring(L, 1, &len);
    CobolFormatOptions opt = COBOL_FORMAT_OPTIONS_DEFAULT;
    if (lua_istable(L, 3)) {
        lua_pushvalue(L, 3);
        read_indent_field(L, &opt.indent);
        lua_getfield(L, -1, "align_pic");
        if (lua_type(L, -1) == LUA_TBOOLEAN) opt.align_pic = lua_toboolean(L, -1) != 0;
        lua_pop(L, 2);
    }
    CobolFormatResult r = cobol_format(sv_make(src, len), opt);
    Str error = str_from_cstr(r.error ? r.error : "");
    const int n = push_result(L, r.ok, &r.text, &error, r.error_line);
    str_free(&error);
    str_free(&r.text);
    return n;
}

// mep.format_tcl(text[, width[, spec]]) -> the text formatted as Tcl, or nil plus an error message
//
// mep's own Tcl formatter (tcl_format.h), the builtin behind `gf` in a
// Tcl buffer. `spec` is the mep.format_languages entry: its `indent`
// (columns) is the formatter's option. On failure it returns nil, the reason
// and the 1-based line. Generated by tools/new_language.py.
/**
 * @brief Implements mep.format_tcl(text, width?, spec?).
 * @param L Lua state; arg 1 the text, arg 2 the column width, arg 3 the format_languages entry.
 * @return Number of values pushed (1: the text; or 3: nil, a message and the line).
 */
int l_format_tcl(lua_State *L) {
    size_t len = 0;
    const char *src = luaL_checklstring(L, 1, &len);
    TclFormatOptions opt = TCL_FORMAT_OPTIONS_INIT;
    read_width(L, &opt.width);
    read_indent(L, &opt.indent);
    TclFormatResult r = tcl_format_source(sv_make(src, len), &opt);
    const int n = push_result(L, r.ok, &r.text, &r.error, r.error_line);
    tcl_format_result_free(&r);
    return n;
}

// mep.format_swift(text[, width[, spec]]) -> the text formatted as Swift, or nil plus an error message
//
// mep's own Swift formatter (swift_format.h), the builtin behind `gf` in a
// Swift buffer: indentation and operator spacing, whitespace only. `spec` is
// the mep.format_languages entry: its `indent` (columns) is the formatter's
// option. On failure it returns nil, the reason and the 1-based line.
int l_format_swift(lua_State *L) {
    size_t len = 0;
    const char *src = luaL_checklstring(L, 1, &len);
    SwiftFormatOptions opt = SWIFT_FORMAT_OPTIONS_INIT;
    read_width(L, &opt.width);
    read_indent(L, &opt.indent);
    SwiftFormatResult r = swift_format_source(sv_make(src, len), &opt);
    const int n = push_result(L, r.ok, &r.text, &r.error, r.error_line);
    swift_format_result_free(&r);
    return n;
}

// mep.format_octave(text[, width[, spec]]) -> the text formatted as Octave, or nil plus an error message
//
// mep's own Octave formatter (octave_format.h): MISS_HIT's mh_style
// layout, the builtin behind `gf` in a .m buffer. From the
// mep.format_languages entry: `indent` (columns, mh_style's tab_width) and
// `semicolons` (true: end every statement with ';' as mh_style does). A .m
// that reads as Objective-C (m_dialect.h) is refused. On failure it returns nil, the reason and the 1-based line.
/**
 * @brief Implements mep.format_octave(text, width?, spec?).
 * @param L Lua state; arg 1 the text, arg 2 the column width, arg 3 the format_languages entry.
 * @return Number of values pushed (1: the text; or 3: nil, a message and the line).
 */
int l_format_octave(lua_State *L) {
    size_t len = 0;
    const char *src = luaL_checklstring(L, 1, &len);
    OctaveFormatOptions opt;
    octave_format_options_init(&opt);
    read_width(L, &opt.width);
    if (lua_istable(L, 3)) {
        lua_getfield(L, 3, "indent");
        if (lua_type(L, -1) == LUA_TNUMBER) {
            const lua_Integer n = lua_tointeger(L, -1);
            if (n >= 2 && n <= 16) opt.indent = (int)n;
        }
        lua_pop(L, 1);
        lua_getfield(L, 3, "semicolons");
        opt.add_semicolons = lua_toboolean(L, -1) != 0;
        lua_pop(L, 1);
    }
    if (strcmp(m_dialect(sv_make(src, len)), "octave") != 0) {
        lua_pushnil(L);
        lua_pushliteral(L, "this file reads as Objective-C, not Octave: not formatted");
        lua_pushnil(L);
        return 3;
    }
    OctaveFormatResult r;
    memset(&r, 0, sizeof r);
    octave_format(sv_make(src, len), &opt, &r);
    const int n = push_result(L, r.ok, &r.text, &r.error, r.error_line);
    octave_format_result_free(&r);
    return n;
}

// mep.format_gap(text[, width[, spec]]) -> the text formatted as GAP, or nil plus an error message
//
// mep's own GAP formatter (gap_format.h), the builtin behind `gf` in a .g,
// .gi, .gd or .gap buffer. GAP has no standard formatter: this one
// re-indents the way GAP's own function printer lays a function out and
// keeps every token, comment and line break. `width` is accepted and
// unused (lines are never re-wrapped); `spec` is the mep.format_languages
// entry, whose `indent` (columns, default 4) is the step. On a file that
// does not parse it returns nil, GAP's syntax error and its 1-based line.
/**
 * @brief Implements mep.format_gap(text, width?, spec?): re-indents GAP source.
 * @param L Lua state; arg 1 the text, arg 2 the column width (unused), arg 3 the format_languages entry.
 * @return Number of values pushed (1: the text; or 3: nil, a message and the line).
 */
int l_format_gap(lua_State *L) {
    size_t len = 0;
    const char *src = luaL_checklstring(L, 1, &len);
    int indent = 4;
    read_indent(L, &indent);
    GapFormatResult r = gap_format(sv_make(src, len), indent);
    const int n = push_result(L, r.ok, &r.text, &r.error, r.error_line);
    gap_format_result_free(&r);
    return n;
}

// mep.format_lua(text[, width[, spec]]) -> the text formatted as Lua, or nil plus an error message
//
// mep's own Lua formatter (lua_format.h), the builtin behind `gf` in a
// Lua buffer. `spec` is the mep.format_languages entry: its `indent`
// (columns) is the formatter's option. On failure it returns nil, the reason
// and the 1-based line. Generated by tools/new_language.py.
/**
 * @brief Implements mep.format_lua(text, width?, spec?).
 * @param L Lua state; arg 1 the text, arg 2 the column width, arg 3 the format_languages entry.
 * @return Number of values pushed (1: the text; or 3: nil, a message and the line).
 */
int l_format_lua(lua_State *L) {
    size_t len = 0;
    const char *src = luaL_checklstring(L, 1, &len);
    LuaFormatOptions opt = LUA_FORMAT_OPTIONS_INIT;
    read_width(L, &opt.width);
    if (lua_istable(L, 3)) {
        lua_pushvalue(L, 3);
        read_indent_field(L, &opt.indent);
        read_bool_field(L, "tabs", &opt.use_tabs);
        lua_pop(L, 1);
    }
    LuaFormatResult r;
    lua_format(sv_make(src, len), &opt, &r);
    const int n = push_result(L, r.ok, &r.text, &r.error, r.error_line);
    lua_format_result_free(&r);
    return n;
}

// mep.format_js(text[, width[, spec]]) -> the text formatted as JavaScript
// (JSX included), or nil plus an error message and the 1-based line.
// mep's own JavaScript/TypeScript formatter (js_format.h), a port of
// Prettier 3.6.2, the builtin behind `gf` in a .js/.jsx/.mjs/.cjs and a
// .ts/.mts/.cts/.tsx buffer. The spec's `dialect` is 'ts' (TypeScript) or
// 'tsx' (TypeScript with JSX), JavaScript when absent; its `indent`,
// `tabs`, `semi` and `single_quote` are Prettier's tabWidth, useTabs, semi
// and singleQuote.
/**
 * @brief Implements mep.format_js(text, width?, spec?).
 * @param L Lua state; arg 1 the text, arg 2 the column width, arg 3 the format_languages entry.
 * @return Number of values pushed (1: the text; or 3: nil, a message and the line).
 */
int l_format_js(lua_State *L) {
    size_t len = 0;
    const char *src = luaL_checklstring(L, 1, &len);
    JsFormatOptions opt;
    js_format_options_init(&opt);
    read_width(L, &opt.width);
    if (lua_istable(L, 3)) {
        lua_getfield(L, 3, "dialect");
        if (lua_type(L, -1) == LUA_TSTRING) {
            const char *d = lua_tostring(L, -1);
            if (strcmp(d, "ts") == 0) js_format_set_dialect_for_path(&opt, SV_LIT("x.ts"));
            else if (strcmp(d, "tsx") == 0) js_format_set_dialect_for_path(&opt, SV_LIT("x.tsx"));
        }
        lua_pop(L, 1);
        lua_pushvalue(L, 3);
        read_indent_field(L, &opt.indent);
        read_bool_field(L, "tabs", &opt.use_tabs);
        read_bool_field(L, "semi", &opt.semi);
        read_bool_field(L, "single_quote", &opt.single_quote);
        lua_pop(L, 1);
    }
    JsFormatResult r;
    js_format(&r, sv_make(src, len), &opt);
    const int n = push_result(L, r.ok, &r.text, &r.error, r.error_line);
    js_format_result_free(&r);
    return n;
}

/* ---------------------------------------------------------------------------
 * Formatters whose engines are C but whose bindings used to be in
 * lua_bind.cpp (the pure-C sprint, plans/PURE_C_SPRINT_PLAN.md S1). Same
 * arguments, defaults and returns as the C++ bindings they replace.
 * ------------------------------------------------------------------------- */

// mep.format_zig(text[, width[, spec]]) -> the text formatted as Zig, or nil plus an error message
//
// mep's own Zig formatter (zig_format_driver.h), the builtin behind `gf` in a Zig
// buffer. zig fmt has no options: `width` and `spec.indent` are accepted
// and ignored. On failure it returns nil, the reason and the 1-based line.
int l_format_zig(lua_State *L) {
    size_t len = 0;
    const char *src = luaL_checklstring(L, 1, &len);
    ZigFormatResult r = zig_format_source(sv_make(src, len), ZIG_FORMAT_AUTO);
    const int n = push_result(L, r.ok, &r.text, &r.error, r.error_line);
    zig_format_result_free(&r);
    return n;
}

// mep.format_vb(text[, width[, spec]]) -> the text formatted as Visual Basic, or nil plus an error message
//
// mep's own Visual Basic formatter (vb_format.h). `spec.indent` (columns)
// is the formatter's option. On failure it returns nil, the reason and the
// 1-based line.
int l_format_vb(lua_State *L) {
    size_t len = 0;
    const char *src = luaL_checklstring(L, 1, &len);
    VbFormatOptions opt = {.width = 100, .indent = 4};
    read_width(L, &opt.width);
    read_indent(L, &opt.indent);
    VbFormatResult r = vb_format_source(sv_make(src, len), &opt);
    const int n = push_result(L, r.ok, &r.text, &r.error, r.error_line);
    vb_format_result_free(&r);
    return n;
}

// mep.format_php(text[, width[, spec]]) -> the text formatted as PHP, or nil plus an error message
//
// mep's own PHP formatter (php_format.h). `spec.indent` (columns) is the
// formatter's option. On failure it returns nil, the reason and the 1-based
// line.
int l_format_php(lua_State *L) {
    size_t len = 0;
    const char *src = luaL_checklstring(L, 1, &len);
    PhpFormatOptions opt = {.width = 120, .indent = 4};
    read_width(L, &opt.width);
    read_indent(L, &opt.indent);
    PhpFormatResult r;
    memset(&r, 0, sizeof r);
    php_format(sv_make(src, len), &opt, &r);
    const int n = push_result(L, r.ok, &r.text, &r.error, r.error_line);
    php_format_result_free(&r);
    return n;
}

// mep.format_pascal(text[, width[, spec]]) -> the text formatted as Pascal, or nil plus an error message
//
// mep's own Pascal formatter (pascal_format.h): indentation from the block
// structure, spacing around `:=` and after commas, whitespace only.
// `spec.indent` (columns) is the formatter's option. On failure it returns
// nil, the reason and the 1-based line.
int l_format_pascal(lua_State *L) {
    size_t len = 0;
    const char *src = luaL_checklstring(L, 1, &len);
    PascalFormatOptions opt = {.width = 100, .indent = 2};
    read_width(L, &opt.width);
    read_indent(L, &opt.indent);
    PascalFormatResult r;
    memset(&r, 0, sizeof r);
    pascal_format(sv_make(src, len), &opt, &r);
    const int n = push_result(L, r.ok, &r.text, &r.error, r.error_line);
    pascal_format_result_free(&r);
    return n;
}

// mep.format_perl(text[, width[, spec]]) -> the text formatted as Perl, or nil plus an error message
//
// mep's own Perl formatter (perl_format.h): indentation from the block
// structure, trailing whitespace, the final newline; POD, heredocs and
// strings kept. `spec.indent` (columns) forces the step, else it is read
// off the file. A .pl that reads as Prolog (pl_dialect.h) is refused. On
// failure it returns nil, the reason and the 1-based line.
int l_format_perl(lua_State *L) {
    size_t len = 0;
    const char *src = luaL_checklstring(L, 1, &len);
    PerlFormatOptions opt = {.width = 100, .indent = 0};
    read_width(L, &opt.width);
    read_indent(L, &opt.indent);
    const StrView text = sv_make(src, len);
    if (strcmp(pl_dialect(text), "perl") != 0) {
        lua_pushnil(L);
        lua_pushliteral(L, "this file reads as Prolog, not Perl: not formatted");
        lua_pushnil(L);
        return 3;
    }
    PerlFormatResult r;
    memset(&r, 0, sizeof r);
    perl_format(text, &opt, &r);
    const int n = push_result(L, r.ok, &r.text, &r.error, r.error_line);
    perl_format_result_free(&r);
    return n;
}

// mep.pl_dialect(text) -> "perl" or "prolog"
//
// The language of a .pl/.pm/.t file's text (pl_dialect.h): Perl unless it
// clearly reads as Prolog.
int l_pl_dialect(lua_State *L) {
    size_t len = 0;
    const char *src = luaL_checklstring(L, 1, &len);
    lua_pushstring(L, pl_dialect(sv_make(src, len)));
    return 1;
}

// mep.m_dialect(text) -> "octave" or "objc"
//
// The language of a .m file's text (m_dialect.h): Octave unless it clearly
// reads as Objective-C.
int l_m_dialect(lua_State *L) {
    size_t len = 0;
    const char *src = luaL_checklstring(L, 1, &len);
    lua_pushstring(L, m_dialect(sv_make(src, len)));
    return 1;
}

// mep.objc_header(text) -> boolean
//
// Whether a .h file's text reads as an Objective-C header (m_dialect.h).
// Conservative: C and C++ headers answer false.
int l_objc_header(lua_State *L) {
    size_t len = 0;
    const char *src = luaL_checklstring(L, 1, &len);
    lua_pushboolean(L, m_dialect_objc_header(sv_make(src, len)) ? 1 : 0);
    return 1;
}

// mep.format_mepml(text[, width]) -> the text formatted as mepml, plus the
// number of changes left out (they would have changed what the document
// says); nil plus an error message when it can't be formatted.
//
// mep's own mepml formatter (mepml_format.h): prose refilled to `width`
// columns -- `:set textwidth` when no width is given -- tables aligned,
// blank lines tidied. Code blocks are left to their own formatters.
int l_format_mepml(lua_State *L) {
    size_t len = 0;
    const char *src = luaL_checklstring(L, 1, &len);
    MepmlFormatDocumentOptions opt;
    opt.width = editor_text_width_effective(lua_env_editor(L));
    if (!lua_isnoneornil(L, 2)) {
        const lua_Integer w = luaL_checkinteger(L, 2);
        if (w > 0 && w <= 1000) opt.width = (int)w;
    }
    MepmlFormatDocumentResult r;
    mepml_format_document(sv_make(src, len), &opt, &r);
    if (!r.ok) {
        lua_pushnil(L);
        lua_pushlstring(L, str_cstr(&r.error), r.error.len);
        lua_pushinteger(L, r.error_line);
        mepml_format_document_result_free(&r);
        return 3;
    }
    lua_pushlstring(L, str_cstr(&r.text), r.text.len);
    lua_pushinteger(L, r.kept);
    mepml_format_document_result_free(&r);
    return 2;
}

// mep.format_c(text[, width[, spec]]) -> the text formatted as C, or nil plus an error message
//
// mep's own C formatter (c_format.h), the builtin behind `gf` in a .c
// buffer -- clang-format's LLVM layout, no clang-format. `width` is the
// column limit; `spec` is the mep.format_languages entry, whose `indent`
// (a number of columns), `tabs` (true: one tab per level, `indent` --
// default 8 -- columns wide) and `case_indent` (true: case labels a level
// in from their switch) override the LLVM defaults. On a file it cannot lay
// out without changing it returns nil, the reason and the 1-based line.
int l_format_c(lua_State *L) {
    size_t len = 0;
    const char *src = luaL_checklstring(L, 1, &len);
    CFmtOptions opt;
    cfmt_options_default(&opt);
    if (!lua_isnoneornil(L, 2)) {
        const lua_Integer w = luaL_checkinteger(L, 2);
        if (w > 0 && w <= 1000) opt.column_limit = (unsigned)w;
    }
    if (lua_istable(L, 3)) {
        lua_getfield(L, 3, "indent");
        const bool has_indent = lua_type(L, -1) == LUA_TNUMBER;
        if (has_indent) {
            const lua_Integer n = lua_tointeger(L, -1);
            if (n > 0 && n <= 16) opt.indent_width = (unsigned)n;
        }
        lua_pop(L, 1);
        lua_pushvalue(L, 3);
        read_bool_field(L, "tabs", &opt.use_tabs);
        read_bool_field(L, "case_indent", &opt.indent_case_labels);
        lua_pop(L, 1);
        // One tab per level: a tab is `indent` columns wide, 8 when unset.
        if (opt.use_tabs) {
            if (!has_indent) opt.indent_width = 8;
            opt.tab_width = opt.indent_width;
        }
    }
    CFmtResult r;
    memset(&r, 0, sizeof r);
    if (!cfmt_format(sv_make(src, len), &opt, &r)) {
        cfmt_result_free(&r);
        lua_pushnil(L);
        lua_pushliteral(L, "formatter raw token begins past source");
        lua_pushnil(L);
        return 3;
    }
    const int n = push_result(L, r.ok, &r.text, &r.error, r.error_line);
    cfmt_result_free(&r);
    return n;
}

typedef struct LispRuleSlot {
    Str name, spec;
} LispRuleSlot;

static int lisp_rule_cmp(const void *a, const void *b, void *ctx) {
    (void)ctx;
    const Str *x = &((const LispRuleSlot *)a)->name;
    const Str *y = &((const LispRuleSlot *)b)->name;
    const size_t n = x->len < y->len ? x->len : y->len;
    const int c = n ? memcmp(str_cstr(x), str_cstr(y), n) : 0;
    if (c != 0) return c;
    return x->len < y->len ? -1 : (x->len > y->len ? 1 : 0);
}

// mep.format_lisp(text[, width[, spec]]) -> the text formatted as Common Lisp, or nil plus an error message
//
// mep's own Common Lisp formatter (lisp_format.h) -- the indentation Emacs's
// common-lisp-indent-function gives. It never re-breaks lines, so `width`
// is unused; `spec.indent` ({['my-macro'] = '1', ['with-foo'] = 'let', ...},
// operator names lower-case and without a package) adds or replaces
// indentation specs. On a file that does not read, or a layout it cannot
// prove kept every token, it returns nil, the reason and the 1-based line.
int l_format_lisp(lua_State *L) {
    size_t len = 0;
    const char *src = luaL_checklstring(L, 1, &len);
    LispRuleSlot *slots = NULL;
    size_t count = 0, cap = 0;
    if (lua_istable(L, 3)) {
        lua_getfield(L, 3, "indent");
        if (lua_istable(L, -1)) {
            lua_pushnil(L);
            while (lua_next(L, -2) != 0) {
                if (lua_type(L, -2) == LUA_TSTRING &&
                    (lua_type(L, -1) == LUA_TNUMBER || lua_type(L, -1) == LUA_TSTRING)) {
                    char number[32];
                    const char *spec;
                    if (lua_type(L, -1) == LUA_TNUMBER) {
                        snprintf(number, sizeof number, "%lld", (long long)lua_tointeger(L, -1));
                        spec = number;
                    } else {
                        spec = lua_tostring(L, -1);
                    }
                    if (count == cap) {
                        cap = cap ? cap * 2 : 8;
                        slots = xrealloc(slots, cap * sizeof *slots);
                    }
                    slots[count].name = str_from(sv_from_cstr(lua_tostring(L, -2)));
                    slots[count].spec = str_from(sv_from_cstr(spec));
                    count++;
                }
                lua_pop(L, 1);
            }
        }
        lua_pop(L, 1);
    }
    // In name order, as the C++ binding's std::map gave them.
    sort_stable(slots, count, sizeof *slots, lisp_rule_cmp, NULL);
    LispFormatRule *rules = count ? xmalloc(count * sizeof *rules) : NULL;
    for (size_t i = 0; i < count; i++) {
        rules[i].name = str_view(&slots[i].name);
        rules[i].spec = str_view(&slots[i].spec);
    }
    LispFormatResult r = lisp_format(sv_make(src, len), rules, count);
    const int n = push_result(L, r.ok, &r.text, &r.error, r.error_line);
    lisp_format_free(&r);
    free(rules);
    for (size_t i = 0; i < count; i++) {
        str_free(&slots[i].name);
        str_free(&slots[i].spec);
    }
    free(slots);
    return n;
}

// mep.format_clojure(text[, width]) -> the text formatted as Clojure, or nil plus an error message
//
// mep's own Clojure formatter (clojure_format.h), the builtin behind `gf`
// in a .clj/.cljs/.cljc/.edn/.bb buffer -- cljfmt's layout with its default
// options, no cljfmt and no JVM. Like cljfmt it never re-breaks lines, so
// `width` is unused. On a file that does not read, or a layout it cannot
// prove kept every token, it returns nil, the reason and the 1-based line.
int l_format_clojure(lua_State *L) {
    size_t len = 0;
    const char *src = luaL_checklstring(L, 1, &len);
    CljFormatResult r = clj_format(sv_make(src, len));
    const int n = push_result(L, r.ok, &r.text, &r.error, r.error_line);
    clj_format_result_free(&r);
    return n;
}
