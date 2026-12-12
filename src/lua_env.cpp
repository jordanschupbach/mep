#include "lua_env.h"
#include "platform_compat.h"
#include "file_dialog.h"

#include "audio_capture.h"
#include "frame_activity.h"

#include "cad_fem_api.h"
#include "http_client.h"
#include "http_server.h"
#include "pdf_raster.h"
#include "pdf_filters.h"
#include "pdf_xref.h"
#include "xml_doc.h"
#include "tex/tex_backend.h"
#include "url_util.h"
#include "doc_export.h"
#include "cpp_format.h"
#include "python_format.h"
#include "editor.h"
#include "python_doc_format.h"
#include "model3d_blend_import.h"
#include "base64.h"
#include "png_codec.h"
#include "text_quality.h"
#include "job.h"
#include "org_doc.h"
#include "project_search.h"
#include "git/git.h"
#include "git/git_job.h"
#include "maxima_format.h"
#include "bash_format.h"
#include "sql_format.h"
#include "clojure_format.h"
#include "nix_format.h"
#include "vb_format.h"
#include "php_format.h"
#include "perl_format.h"
#include "swift_format.h"
#include "pascal_format.h"
#include "pl_dialect.h"
#include "m_dialect.h"
#include "ocaml_format.h"
#include "apl_format.h"
#include "ruby_format.h"
#include "nim_format.h"
#include "java_format.h"
#include "kotlin_format.h"
#include "zig_format.h"
#include "gap_format.h"
#include "rust_format.h"
#include "go_format.h"
#include "julia_format.h"
#include "fish_format.h"
#include "fortran_format.h"
#include "cobol_format.h"
#include "tcl_format.h"
#include "octave_format.h"
#include "scheme_format.h"
#include "lua_format.h"
#include "js_format.h"
#include "crystal_format.h"
#include "csharp_format.h"
#include "c_format.h"
#include "mepml_format.h"
#include "lisp_format.h"
#include "r_format.h"
#include "tcp_client.h"
#include "test_drivers.h"
#include "test_runner.h"
#include "treesitter.h"

#include <algorithm>
#include <chrono>
#include <array>
#include <ctime>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <unordered_set>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <memory>
#include <set>
#include <sstream>
#include <string>
#include <optional>
#include <system_error>
#include <unordered_map>
#include <thread>
#include <utility>
#include <vector>

#if !defined(__EMSCRIPTEN__)
#include <filesystem>
#if defined(__linux__)
#include <unistd.h>
#elif defined(__APPLE__)
#include <unistd.h>
#include <mach-o/dyld.h>  // _NSGetExecutablePath, the readlink(/proc/self/exe) equivalent
#endif
#endif

extern "C" {
#include "lauxlib.h"
#include "lua.h"
#include "lualib.h"
}

#include "gfx/audio.h"
#include "gfx/platform.h"

#include "git/util.h"
#include "json.h"
#include "mepml_convert.h"
#include "persist.h"

// Defined in main.cpp -- returns the fixed-width glyph advance (in pixels)
// of the active font, needed below to convert a fraction of the window's
// pixel width into a character-column count for mep.sidebar_default_cols.
extern float GetCharWidthPx();
// Defined in main.cpp -- returns the current editor font size in pixels
// (g_font_size). Needed by kBuiltinOrgLatex's mep.font_size() binding; see
// its own comment for why.
extern float GetFontSizePx();
// Defined in main.cpp -- sets the interface zoom (PreviewFontSize plus the
// menu-label relayout it needs), the setter half of mep.font_size(). Already
// used by Editor::MepmlPresent* for a full-screen deck; the Settings panel's
// "Interface font size" row is the second caller.
extern void SetFontSizePx(float px);
// main.cpp: the editor's own typesetter, a LaTeX fragment to a PNG.
extern bool MathRenderFastPng(const std::string &body, float px, const std::string &path);
// Defined in main.cpp -- drops any cached inline-image texture for an
// already-resolved path, forcing an unconditional reload on next use. See
// its own comment (EvictOrgInlineImageTexture, main.cpp) for why
// mep.org_babel_execute (kBuiltinOrgBabel) needs this rather than trusting
// GetOrLoadOrgInlineImageTexture's own mtime-based cache alone.
extern void InvalidateOrgInlineImageTexture(const std::string &path);

namespace {

const char *kEditorRegistryKey = "__mep_editor";
const char *kLuaEnvRegistryKey = "__mep_luaenv";

/**
 * @brief Retrieves the Editor pointer stashed in the Lua registry at startup, for use by mep.* bindings.
 * @param L Lua state whose registry holds the editor pointer.
 * @return The Editor instance this Lua state is bound to.
 */
Editor *GetEditor(lua_State *L) {
    lua_getfield(L, LUA_REGISTRYINDEX, kEditorRegistryKey);
    Editor *ed = static_cast<Editor *>(lua_touserdata(L, -1));
    lua_pop(L, 1);
    return ed;
}

/**
 * @brief Retrieves the LuaEnv pointer stashed in the Lua registry at startup, for use by mep.* bindings.
 * @param L Lua state whose registry holds the LuaEnv pointer.
 * @return The LuaEnv instance that owns this Lua state.
 */
LuaEnv *GetLuaEnv(lua_State *L) {
    lua_getfield(L, LUA_REGISTRYINDEX, kLuaEnvRegistryKey);
    LuaEnv *env = static_cast<LuaEnv *>(lua_touserdata(L, -1));
    lua_pop(L, 1);
    return env;
}

// Reads a ref for `field` out of the table at stack index `tbl_idx`, or
// LUA_NOREF if absent/not a function.
/**
 * @brief Reads a function-valued field out of a Lua table and stores it in the registry as a callable reference.
 * @param L Lua state.
 * @param tbl_idx Stack index of the table to read the field from.
 * @param field Name of the field to look up.
 * @return A registry reference to the field's function, or LUA_NOREF if the field is absent or not a function.
 */
int RefField(lua_State *L, int tbl_idx, const char *field) {
    lua_getfield(L, tbl_idx, field);
    if (lua_type(L, -1) != LUA_TFUNCTION) {
        lua_pop(L, 1);
        return LUA_NOREF;
    }
    return luaL_ref(L, LUA_REGISTRYINDEX);
}

// mep.get_line(row) -> string. `row` is 1-indexed, matching Lua/Vim
// convention; the editor's own indices are 0-based.
/**
 * @brief Implements mep.get_line(row): returns the text of a 1-indexed line.
 * @param L Lua state; arg 1 is the 1-indexed row number.
 * @return Number of values pushed (1: the line's text).
 */
int l_get_line(lua_State *L) {
    int row = static_cast<int>(luaL_checkinteger(L, 1)) - 1;
    std::string text = GetEditor(L)->GetLineForLua(row);
    lua_pushlstring(L, text.data(), text.size());
    return 1;
}

/**
 * @brief Implements mep.set_line(row, text): replaces the content of a 1-indexed line.
 * @param L Lua state; arg 1 is the 1-indexed row number, arg 2 is the replacement text.
 * @return Number of values pushed (0).
 */
int l_set_line(lua_State *L) {
    int row = static_cast<int>(luaL_checkinteger(L, 1)) - 1;
    size_t len = 0;
    const char *s = luaL_checklstring(L, 2, &len);
    GetEditor(L)->SetLineForLua(row, std::string(s, len));
    return 0;
}

// mep.replace_lines(start, end, lines): replaces lines [start, end)
// (1-indexed, end exclusive) with the given array of strings.
/**
 * @brief Implements mep.replace_lines(start, end, lines): replaces a 1-indexed, end-exclusive line range with a new set of lines.
 * @param L Lua state; arg 1 is the 1-indexed start row, arg 2 the 1-indexed exclusive end row, arg 3 an array of replacement strings.
 * @return Number of values pushed (0).
 */
int l_replace_lines(lua_State *L) {
    int start_row = static_cast<int>(luaL_checkinteger(L, 1)) - 1;
    int end_row = static_cast<int>(luaL_checkinteger(L, 2)) - 1;
    luaL_checktype(L, 3, LUA_TTABLE);
    std::vector<std::string> lines;
    lua_Integer n = static_cast<lua_Integer>(lua_rawlen(L, 3));
    for (lua_Integer i = 1; i <= n; i++) {
        lua_rawgeti(L, 3, i);
        lines.emplace_back(luaL_optstring(L, -1, ""));
        lua_pop(L, 1);
    }
    GetEditor(L)->ReplaceLinesForLua(start_row, end_row, lines);
    return 0;
}

/**
 * @brief Implements mep.line_count(): returns the number of lines in the current buffer.
 * @param L Lua state.
 * @return Number of values pushed (1: the line count).
 */
int l_line_count(lua_State *L) {
    lua_pushinteger(L, GetEditor(L)->LineCountForLua());
    return 1;
}

// mep.visual_selection() -> string ("" if no Visual selection is active).
// Charwise/linewise selections join lines with '\n'; a Visual Block
// selection returns one row's slice per line, also '\n'-joined, matching
// how a blockwise register's own text looks (see Editor::YankRange).
// Read-only: unlike y/d in Visual mode, this writes no register and
// leaves the selection itself untouched, so it's safe to call just to
// *look* at what's selected (e.g. before sending it to a REPL/AI chat).
/**
 * @brief Implements mep.visual_selection(): returns the currently selected text without altering the selection or any register.
 * @param L Lua state.
 * @return Number of values pushed (1: the selection's text, "" if none).
 */
int l_visual_selection(lua_State *L) {
    std::string text = GetEditor(L)->CurrentVisualSelectionText();
    lua_pushlstring(L, text.data(), text.size());
    return 1;
}

// mep.visual_range() -> nil | {start_row, start_col, end_row, end_col, kind}.
// The current Visual selection's endpoints, normalized to buffer order
// (start <= end) and 1-indexed like every other row/col in the Lua API;
// `kind` is 'char'/'line'/'block'. nil when no Visual mode is active.
// This is the coordinate-level complement to mep.visual_selection()'s
// text-only view: consumers that rewrite the selected *lines* in place
// (e.g. kBuiltinSpell's duplicate-word dedupe over a line range, via one
// mep.replace_lines call = one undo step) need the range, not the text.
// Like visual_selection it is read-only: no register write, selection
// left untouched. For 'block', start_col/end_col are the rectangle's
// left/right columns (end_col is the line length side when the block is
// in to-end-of-line mode -- callers treating it linewise can ignore cols).
/**
 * @brief Implements mep.visual_range(): returns the current Visual selection's normalized 1-indexed endpoints and kind, or nil if none.
 * @param L Lua state.
 * @return Number of values pushed (1: a table {start_row, start_col, end_row, end_col, kind} or nil).
 */
int l_visual_range(lua_State *L) {
    Editor *ed = GetEditor(L);
    if (!ed->HasVisualSelection()) {
        lua_pushnil(L);
        return 1;
    }
    int start_row, start_col, end_row, end_col;
    const char *kind;
    if (ed->IsVisualBlock()) {
        int top, bottom, left, right;
        ed->VisualBlockRange(top, bottom, left, right);
        start_row = top;
        end_row = bottom;
        start_col = left;
        end_col = (right < 0) ? left : right;
        kind = "block";
    } else {
        CursorPos start, end;
        ed->VisualRange(start, end);
        start_row = start.row;
        start_col = start.col;
        end_row = end.row;
        end_col = end.col;
        kind = (ed->CurrentMode() == Mode::VisualLine) ? "line" : "char";
    }
    lua_createtable(L, 0, 5);
    lua_pushinteger(L, start_row + 1);
    lua_setfield(L, -2, "start_row");
    lua_pushinteger(L, start_col + 1);
    lua_setfield(L, -2, "start_col");
    lua_pushinteger(L, end_row + 1);
    lua_setfield(L, -2, "end_row");
    lua_pushinteger(L, end_col + 1);
    lua_setfield(L, -2, "end_col");
    lua_pushstring(L, kind);
    lua_setfield(L, -2, "kind");
    return 1;
}

// --- Spell checking (src/spell.h, backed by Editor's SpellChecker) ---------
// Thin bindings the kBuiltinSpell Lua module (main.cpp) drives: it owns the
// squiggle-decoration hook, leader-key menu, and suggestion picker, and calls
// through to these for the actual dictionary work.

// mep.spell_ready() -> bool. False until the wordlist has loaded (in which
// case the Lua module skips all squiggle/correction work).
int l_spell_ready(lua_State *L) {
    lua_pushboolean(L, GetEditor(L)->SpellReady());
    return 1;
}

// mep.spell_bad(word) -> bool. True if `word` should be flagged.
int l_spell_bad(lua_State *L) {
    size_t len = 0;
    const char *s = luaL_checklstring(L, 1, &len);
    lua_pushboolean(L, GetEditor(L)->SpellIsBad(std::string(s, len)));
    return 1;
}

// mep.spell_suggest(word) -> { "best", ... }. Empty table if none.
int l_spell_suggest(lua_State *L) {
    size_t len = 0;
    const char *s = luaL_checklstring(L, 1, &len);
    std::vector<std::string> sugg = GetEditor(L)->SpellSuggest(std::string(s, len));
    lua_createtable(L, static_cast<int>(sugg.size()), 0);
    for (size_t i = 0; i < sugg.size(); i++) {
        lua_pushlstring(L, sugg[i].data(), sugg[i].size());
        lua_rawseti(L, -2, static_cast<lua_Integer>(i) + 1);
    }
    return 1;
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
    pyfmt::Options opts;
    if (!lua_isnoneornil(L, 2)) {
        lua_Integer w = luaL_checkinteger(L, 2);
        if (w > 0) opts.line_length = static_cast<int>(w);
    }
    pyfmt::Result r = pyfmt::Format(std::string_view(src, len), opts);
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
    cppfmt::Options opts;
    if (!lua_isnoneornil(L, 2)) {
        lua_Integer w = luaL_checkinteger(L, 2);
        if (w > 0) opts.column_limit = static_cast<int>(w);
    }
    cppfmt::Result r = cppfmt::Format(std::string_view(src, len), opts);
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

// mep.spell_add(word): add to the personal "good" dictionary (nvim zg).
int l_spell_add(lua_State *L) {
    size_t len = 0;
    const char *s = luaL_checklstring(L, 1, &len);
    GetEditor(L)->SpellAddGood(std::string(s, len));
    return 0;
}

// mep.spell_wrong(word): mark as always-misspelled (nvim zw).
int l_spell_wrong(lua_State *L) {
    size_t len = 0;
    const char *s = luaL_checklstring(L, 1, &len);
    GetEditor(L)->SpellAddWrong(std::string(s, len));
    return 0;
}

// mep.spell_enabled([bool]) -> bool. With no argument, queries; with a
// boolean argument, sets and returns the new state.
int l_spell_enabled(lua_State *L) {
    Editor *ed = GetEditor(L);
    if (lua_gettop(L) >= 1 && !lua_isnil(L, 1)) ed->SetSpellEnabled(lua_toboolean(L, 1) != 0);
    lua_pushboolean(L, ed->SpellEnabled());
    return 1;
}

// mep.spell_fix_selection() -> count. Fixes every misspelled word in the
// current Visual selection with its top suggestion, in one undo step.
int l_spell_fix_selection(lua_State *L) {
    lua_pushinteger(L, GetEditor(L)->FixSpellingInVisualSelection());
    return 1;
}

// mep.spell_fix_word() -> count (0 or 1). Fixes the word under the cursor.
int l_spell_fix_word(lua_State *L) {
    lua_pushinteger(L, GetEditor(L)->FixSpellingWordUnderCursor());
    return 1;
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
    rfmt::Options opt;
    if (!lua_isnoneornil(L, 2)) opt.width = static_cast<int>(luaL_checkinteger(L, 2));
    rfmt::Result r = rfmt::Format(std::string(src, len), opt);
    if (!r.ok) {
        lua_pushnil(L);
        lua_pushlstring(L, r.error.data(), r.error.size());
        lua_pushinteger(L, r.error_line);
        return 3;
    }
    lua_pushlstring(L, r.text.data(), r.text.size());
    return 1;
}

// mep.format_maxima(text[, width]) -> the text formatted as Maxima, or nil plus an error message
//
// mep's own Maxima formatter (maxima_format.h), the builtin behind `gf`
// in a `.mac` buffer and in an org `#+begin_src maxima` block -- no
// Maxima installation involved, and no subprocess, so like the R one
// above it answers synchronously. On a file it cannot read it returns
// nil plus a message and the 1-indexed line, and the caller leaves the
// buffer alone.
int l_format_maxima(lua_State *L) {
    size_t len = 0;
    const char *src = luaL_checklstring(L, 1, &len);
    mxfmt::Options opt;
    if (!lua_isnoneornil(L, 2)) opt.width = static_cast<int>(luaL_checkinteger(L, 2));
    mxfmt::Result r = mxfmt::Format(std::string(src, len), opt);
    if (!r.ok) {
        lua_pushnil(L);
        lua_pushlstring(L, r.error.data(), r.error.size());
        lua_pushinteger(L, r.error_line);
        return 3;
    }
    lua_pushlstring(L, r.text.data(), r.text.size());
    return 1;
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
    const cljfmt::Result r = cljfmt::Format(std::string_view(src, len));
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
    luafmt::Options opt;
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
        lua_getfield(L, 3, "tabs");
        if (lua_isboolean(L, -1)) opt.use_tabs = lua_toboolean(L, -1) != 0;
        lua_pop(L, 1);
    }
    const luafmt::Result r = luafmt::Format(std::string_view(src, len), opt);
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
    jsfmt::Options opt;
    if (lua_type(L, 2) == LUA_TNUMBER) {
        const lua_Integer w = lua_tointeger(L, 2);
        if (w >= 20 && w <= 1000) opt.width = static_cast<int>(w);
    }
    if (lua_istable(L, 3)) {
        lua_getfield(L, 3, "dialect");
        if (lua_type(L, -1) == LUA_TSTRING) {
            const std::string_view d = lua_tostring(L, -1);
            if (d == "ts" || d == "tsx") jsfmt::SetDialectForPath(opt, d == "ts" ? "x.ts" : "x.tsx");
        }
        lua_pop(L, 1);
        lua_getfield(L, 3, "indent");
        if (lua_type(L, -1) == LUA_TNUMBER) {
            const lua_Integer n = lua_tointeger(L, -1);
            if (n > 0 && n <= 16) opt.indent = static_cast<int>(n);
        }
        lua_pop(L, 1);
        lua_getfield(L, 3, "tabs");
        if (lua_isboolean(L, -1)) opt.use_tabs = lua_toboolean(L, -1) != 0;
        lua_pop(L, 1);
        lua_getfield(L, 3, "semi");
        if (lua_isboolean(L, -1)) opt.semi = lua_toboolean(L, -1) != 0;
        lua_pop(L, 1);
        lua_getfield(L, 3, "single_quote");
        if (lua_isboolean(L, -1)) opt.single_quote = lua_toboolean(L, -1) != 0;
        lua_pop(L, 1);
    }
    const jsfmt::Result r = jsfmt::Format(std::string_view(src, len), opt);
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
    tclfmt::Options opt;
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
    const tclfmt::Result r = tclfmt::Format(std::string_view(src, len), opt);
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
    octavefmt::Options opt;
    if (lua_type(L, 2) == LUA_TNUMBER) {
        const lua_Integer w = lua_tointeger(L, 2);
        if (w >= 20 && w <= 1000) opt.width = static_cast<int>(w);
    }
    if (lua_istable(L, 3)) {
        lua_getfield(L, 3, "indent");
        if (lua_type(L, -1) == LUA_TNUMBER) {
            const lua_Integer n = lua_tointeger(L, -1);
            if (n >= 2 && n <= 16) opt.indent = static_cast<int>(n);
        }
        lua_pop(L, 1);
        lua_getfield(L, 3, "semicolons");
        opt.add_semicolons = lua_toboolean(L, -1) != 0;
        lua_pop(L, 1);
    }
    if (std::string_view(MDialect(std::string_view(src, len))) != "octave") {
        lua_pushnil(L);
        lua_pushliteral(L, "this file reads as Objective-C, not Octave: not formatted");
        lua_pushnil(L);
        return 3;
    }
    const octavefmt::Result r = octavefmt::Format(std::string_view(src, len), opt);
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
    const juliafmt::Result r = juliafmt::Format(std::string_view(src, len));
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
    gofmt::Options opt;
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
    const gofmt::Result r = gofmt::Format(std::string_view(src, len), opt);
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
    gapfmt::Options opt;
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
    const gapfmt::Result r = gapfmt::Format(std::string_view(src, len), opt);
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

// mep.format_zig(text[, width[, spec]]) -> the text formatted as Zig, or nil plus an error message
//
// mep's own Zig formatter (zig_format.h), the builtin behind `gf` in a
// Zig buffer. `spec` is the mep.format_languages entry: its `indent`
// (columns) is the formatter's option. On failure it returns nil, the reason
// and the 1-based line. Generated by tools/new_language.py.
/**
 * @brief Implements mep.format_zig(text, width?, spec?).
 * @param L Lua state; arg 1 the text, arg 2 the column width, arg 3 the format_languages entry.
 * @return Number of values pushed (1: the text; or 3: nil, a message and the line).
 */
int l_format_zig(lua_State *L) {
    size_t len = 0;
    const char *src = luaL_checklstring(L, 1, &len);
    zigfmt::Options opt;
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
    const zigfmt::Result r = zigfmt::Format(std::string_view(src, len), opt);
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
    kotlinfmt::Options opt;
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
    const kotlinfmt::Result r = kotlinfmt::Format(std::string_view(src, len), opt);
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
    javafmt::Options opt;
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
    const javafmt::Result r = javafmt::Format(std::string_view(src, len), opt);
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
    nimfmt::Options opt;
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
    const nimfmt::Result r = nimfmt::Format(std::string_view(src, len), opt);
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
    rubyfmt::Options opt;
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
    const rubyfmt::Result r = rubyfmt::Format(std::string_view(src, len), opt);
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
    aplfmt::Options opt;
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
    const aplfmt::Result r = aplfmt::Format(std::string_view(src, len), opt);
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

// mep.format_ocaml(text[, width[, spec]]) -> the text formatted as OCaml, or nil plus an error message
//
// mep's own OCaml formatter (ocaml_format.h), the builtin behind `gf` in a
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
    ocamlfmt::Options opt;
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
    const ocamlfmt::Result r = ocamlfmt::Format(std::string_view(src, len), opt);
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

// mep.format_vb(text[, width[, spec]]) -> the text formatted as Visual Basic, or nil plus an error message
//
// mep's own Visual Basic formatter (vb_format.h), the builtin behind `gf` in a
// Visual Basic buffer. `spec` is the mep.format_languages entry: its `indent`
// (columns) is the formatter's option. On failure it returns nil, the reason
// and the 1-based line. Generated by tools/new_language.py.
/**
 * @brief Implements mep.format_vb(text, width?, spec?).
 * @param L Lua state; arg 1 the text, arg 2 the column width, arg 3 the format_languages entry.
 * @return Number of values pushed (1: the text; or 3: nil, a message and the line).
 */
int l_format_vb(lua_State *L) {
    size_t len = 0;
    const char *src = luaL_checklstring(L, 1, &len);
    vbfmt::Options opt;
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
    const vbfmt::Result r = vbfmt::Format(std::string_view(src, len), opt);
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

// mep.format_php(text[, width[, spec]]) -> the text formatted as PHP, or nil plus an error message
//
// mep's own PHP formatter (php_format.h), the builtin behind `gf` in a
// PHP buffer. `spec` is the mep.format_languages entry: its `indent`
// (columns) is the formatter's option. On failure it returns nil, the reason
// and the 1-based line.
/**
 * @brief Implements mep.format_php(text, width?, spec?).
 * @param L Lua state; arg 1 the text, arg 2 the column width, arg 3 the format_languages entry.
 * @return Number of values pushed (1: the text; or 3: nil, a message and the line).
 */
int l_format_php(lua_State *L) {
    size_t len = 0;
    const char *src = luaL_checklstring(L, 1, &len);
    phpfmt::Options opt;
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
    const phpfmt::Result r = phpfmt::Format(std::string_view(src, len), opt);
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

// mep.format_swift(text[, width[, spec]]) -> the text formatted as Swift, or nil plus an error message
//
// mep's own Swift formatter (swift_format.h), the builtin behind `gf` in a
// Swift buffer: indentation and operator spacing, whitespace only. `spec` is the mep.format_languages entry: its `indent`
// (columns) is the formatter's option. On failure it returns nil, the reason
// and the 1-based line.
/**
 * @brief Implements mep.format_swift(text, width?, spec?).
 * @param L Lua state; arg 1 the text, arg 2 the column width, arg 3 the format_languages entry.
 * @return Number of values pushed (1: the text; or 3: nil, a message and the line).
 */
int l_format_swift(lua_State *L) {
    size_t len = 0;
    const char *src = luaL_checklstring(L, 1, &len);
    swiftfmt::Options opt;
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
    const swiftfmt::Result r = swiftfmt::Format(std::string_view(src, len), opt);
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

// mep.format_pascal(text[, width[, spec]]) -> the text formatted as Pascal, or nil plus an error message
//
// mep's own Pascal formatter (pascal_format.h), the builtin behind `gf` in a
// Pascal buffer: indentation from the block structure, spacing around `:=`
// and after commas, whitespace only. `spec` is the mep.format_languages
// entry: its `indent` (columns) is the formatter's option. On failure it returns nil, the reason
// and the 1-based line.
/**
 * @brief Implements mep.format_pascal(text, width?, spec?).
 * @param L Lua state; arg 1 the text, arg 2 the column width, arg 3 the format_languages entry.
 * @return Number of values pushed (1: the text; or 3: nil, a message and the line).
 */
int l_format_pascal(lua_State *L) {
    size_t len = 0;
    const char *src = luaL_checklstring(L, 1, &len);
    pasfmt::Options opt;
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
    const pasfmt::Result r = pasfmt::Format(std::string_view(src, len), opt);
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

// mep.format_perl(text[, width[, spec]]) -> the text formatted as Perl, or nil plus an error message
//
// mep's own Perl formatter (perl_format.h), the builtin behind `gf` in a
// .pl/.pm/.t buffer: indentation from the block structure, trailing
// whitespace, the final newline; POD, heredocs and strings kept. `spec` is the
// mep.format_languages entry: its `indent` (columns) forces the step, else
// it is read off the file. A .pl that reads as Prolog (pl_dialect.h) is
// refused. On failure it returns nil, the reason and the 1-based line.
/**
 * @brief Implements mep.format_perl(text, width?, spec?).
 * @param L Lua state; arg 1 the text, arg 2 the column width, arg 3 the format_languages entry.
 * @return Number of values pushed (1: the text; or 3: nil, a message and the line).
 */
int l_format_perl(lua_State *L) {
    size_t len = 0;
    const char *src = luaL_checklstring(L, 1, &len);
    perlfmt::Options opt;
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
    const std::string_view text(src, len);
    if (std::string_view(PlDialect(text)) != "perl") {
        lua_pushnil(L);
        lua_pushliteral(L, "this file reads as Prolog, not Perl: not formatted");
        lua_pushnil(L);
        return 3;
    }
    const perlfmt::Result r = perlfmt::Format(text, opt);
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

// mep.pl_dialect(text) -> "perl" or "prolog"
//
// The language of a .pl/.pm/.t file's text (pl_dialect.h): Perl unless it
// clearly reads as Prolog. The Perl LSP attach and UI mode ask it (after the
// Lua-side mep.pl_dialect_detectors, which a Prolog mode can extend).
/**
 * @brief Implements mep.pl_dialect(text).
 * @param L Lua state; arg 1 the text.
 * @return 1: the dialect name.
 */
int l_pl_dialect(lua_State *L) {
    size_t len = 0;
    const char *src = luaL_checklstring(L, 1, &len);
    lua_pushstring(L, PlDialect(std::string_view(src, len)));
    return 1;
}

// mep.m_dialect(text) -> "octave" or "objc"
//
// The language of a .m file's text (m_dialect.h): Octave unless it clearly
// reads as Objective-C. mep.buffer_m_dialect (main.cpp) asks it for the
// grammar, the LSP attach, gf and the Run button.
/**
 * @brief Implements mep.m_dialect(text).
 * @param L Lua state; arg 1 the text.
 * @return 1: the dialect name.
 */
int l_m_dialect(lua_State *L) {
    size_t len = 0;
    const char *src = luaL_checklstring(L, 1, &len);
    lua_pushstring(L, MDialect(std::string_view(src, len)));
    return 1;
}

// mep.objc_header(text) -> boolean
//
// Whether a .h file's text reads as an Objective-C header (m_dialect.h's
// ObjcHeader: an @interface/@protocol/@class line, NS_ASSUME_NONNULL_BEGIN,
// an #import of Foundation and the like). Conservative: C and C++ headers
// answer false.
/**
 * @brief Implements mep.objc_header(text).
 * @param L Lua state; arg 1 the text.
 * @return 1: whether the text reads as an Objective-C header.
 */
int l_objc_header(lua_State *L) {
    size_t len = 0;
    const char *src = luaL_checklstring(L, 1, &len);
    lua_pushboolean(L, ObjcHeader(std::string_view(src, len)) ? 1 : 0);
    return 1;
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
    nixfmt::Options opt;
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
        lua_getfield(L, 3, "strict");
        if (lua_isboolean(L, -1)) opt.strict = lua_toboolean(L, -1) != 0;
        lua_pop(L, 1);
    }
    const nixfmt::Result r = nixfmt::Format(std::string_view(src, len), opt);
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
    fishfmt::Options opt;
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
    const fishfmt::Result r = fishfmt::Format(std::string_view(src, len), opt);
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
    fortranfmt::Options opt;
    if (lua_type(L, 2) == LUA_TNUMBER) {
        const lua_Integer w = lua_tointeger(L, 2);
        if (w >= 20 && w <= 1024) opt.width = static_cast<int>(w);
    }
    if (lua_istable(L, 3)) {
        lua_getfield(L, 3, "indent");
        if (lua_type(L, -1) == LUA_TNUMBER) {
            const lua_Integer n = lua_tointeger(L, -1);
            if (n > 0 && n <= 16) opt.indent = static_cast<int>(n);
        }
        lua_pop(L, 1);
        lua_getfield(L, 3, "fixed_form");
        if (lua_toboolean(L, -1)) opt.fixed_form = true;
        lua_pop(L, 1);
    }
    const fortranfmt::Result r = fortranfmt::Format(std::string_view(src, len), opt);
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
    cobolfmt::Options opt;
    if (lua_istable(L, 3)) {
        lua_getfield(L, 3, "indent");
        if (lua_type(L, -1) == LUA_TNUMBER) {
            const lua_Integer n = lua_tointeger(L, -1);
            if (n > 0 && n <= 16) opt.indent = static_cast<int>(n);
        }
        lua_pop(L, 1);
        lua_getfield(L, 3, "align_pic");
        if (lua_type(L, -1) == LUA_TBOOLEAN) opt.align_pic = lua_toboolean(L, -1) != 0;
        lua_pop(L, 1);
    }
    const cobolfmt::Result r = cobolfmt::Format(std::string_view(src, len), opt);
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

// mep.format_mepml(text[, width]) -> the text formatted as mepml, plus the
// number of changes left out (they would have changed what the document
// says); nil plus an error message when it can't be formatted.
//
// mep's own mepml formatter (mepml_format.h), the builtin behind `gf` in a
// .mepml buffer outside its code blocks: prose refilled to `width` columns
// -- `:set textwidth` when no width is given -- tables aligned, blank lines
// tidied. Code blocks are left to their own languages' formatters.
/**
 * @brief Implements mep.format_mepml(text, width?): formats a mepml document.
 * @param L Lua state; arg 1 the text, arg 2 the column width (default :set textwidth).
 * @return Number of values pushed (2: the text and the count of changes left out; or nil and a message).
 */
int l_format_mepml(lua_State *L) {
    size_t len = 0;
    const char *src = luaL_checklstring(L, 1, &len);
    mepml::FormatDocumentOptions opt;
    opt.width = GetEditor(L)->TextWidth();
    if (!lua_isnoneornil(L, 2)) {
        const lua_Integer w = luaL_checkinteger(L, 2);
        if (w > 0 && w <= 1000) opt.width = static_cast<int>(w);
    }
    const mepml::FormatDocumentResult r = mepml::FormatDocument(std::string(src, len), opt);
    if (!r.ok) {
        lua_pushnil(L);
        lua_pushlstring(L, r.error.data(), r.error.size());
        lua_pushinteger(L, r.error_line);
        return 3;
    }
    lua_pushlstring(L, r.text.data(), r.text.size());
    lua_pushinteger(L, r.kept);
    return 2;
}

// mep.format_c(text[, width[, spec]]) -> the text formatted as C, or nil plus an error message
//
// mep's own C formatter (c_format.h), the builtin behind `gf` in a .c
// buffer -- clang-format's LLVM layout, no clang-format. `width` is the
// column limit; `spec` is the mep.format_languages entry, whose `indent`
// (a number of columns), `tabs` (true: one tab per level, `indent` --
// default 8 -- columns wide) and `case_indent`
// (true: case labels a level in from their switch) override the LLVM
// defaults. On a file it cannot lay out without changing it returns nil,
// the reason and the 1-based line, and the caller leaves the buffer alone.
int l_format_c(lua_State *L) {
    size_t len = 0;
    const char *src = luaL_checklstring(L, 1, &len);
    cfmt::Options opt;
    if (!lua_isnoneornil(L, 2)) {
        const lua_Integer w = luaL_checkinteger(L, 2);
        if (w > 0 && w <= 1000) opt.column_limit = static_cast<unsigned>(w);
    }
    if (lua_istable(L, 3)) {
        lua_getfield(L, 3, "indent");
        if (lua_type(L, -1) == LUA_TNUMBER) {
            const lua_Integer n = lua_tointeger(L, -1);
            if (n > 0 && n <= 16) opt.indent_width = static_cast<unsigned>(n);
        }
        lua_pop(L, 1);
        lua_getfield(L, 3, "tabs");
        if (lua_isboolean(L, -1)) opt.use_tabs = lua_toboolean(L, -1) != 0;
        lua_pop(L, 1);
        lua_getfield(L, 3, "case_indent");
        if (lua_isboolean(L, -1)) opt.indent_case_labels = lua_toboolean(L, -1) != 0;
        lua_pop(L, 1);
        // One tab per level: a tab is `indent` columns wide, 8 when unset.
        if (opt.use_tabs) {
            lua_getfield(L, 3, "indent");
            if (lua_type(L, -1) != LUA_TNUMBER) opt.indent_width = 8;
            lua_pop(L, 1);
            opt.tab_width = opt.indent_width;
        }
    }
    const cfmt::Result r = cfmt::Format(std::string_view(src, len), opt);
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

// mep.format_lisp(text[, width[, spec]]) -> the text formatted as Common Lisp, or nil plus an error message
//
// mep's own Common Lisp formatter (lisp_format.h), the builtin behind `gf`
// in a .lisp/.lsp/.cl/.asd buffer -- the indentation Emacs's
// common-lisp-indent-function gives, no Emacs. It never re-breaks lines,
// so `width` is unused; `spec` is the mep.format_languages entry, whose
// `indent` table ({['my-macro'] = '1', ['with-foo'] = 'let', ...}, the
// operator names lower-case and without a package) adds or replaces
// indentation specs. On a file that does not read, or a layout it cannot
// prove kept every token, it returns nil, the reason and the 1-based line.
int l_format_lisp(lua_State *L) {
    size_t len = 0;
    const char *src = luaL_checklstring(L, 1, &len);
    lispfmt::Options opt;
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
    const lispfmt::Result r = lispfmt::Format(std::string_view(src, len), opt);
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

// mep.cursor() -> row, col (both 1-indexed).
/**
 * @brief Implements mep.cursor(): returns the current cursor position.
 * @param L Lua state.
 * @return Number of values pushed (2: 1-indexed row and column).
 */
int l_cursor(lua_State *L) {
    int row = 0, col = 0;
    GetEditor(L)->GetCursorForLua(&row, &col);
    lua_pushinteger(L, row + 1);
    lua_pushinteger(L, col + 1);
    return 2;
}

/**
 * @brief Implements mep.set_cursor(row, col): moves the cursor to a 1-indexed position.
 * @param L Lua state; arg 1 is the 1-indexed row, arg 2 the 1-indexed column.
 * @return Number of values pushed (0).
 */
int l_set_cursor(lua_State *L) {
    int row = static_cast<int>(luaL_checkinteger(L, 1)) - 1;
    int col = static_cast<int>(luaL_checkinteger(L, 2)) - 1;
    GetEditor(L)->SetCursorForLua(row, col);
    return 0;
}

// mep.current_buffer() -> the active pane's own buffer id.
/**
 * @brief Implements mep.current_buffer(): returns the active pane's buffer id.
 * @param L Lua state.
 * @return Number of values pushed (1: the current buffer id).
 */
int l_current_buffer(lua_State *L) {
    lua_pushinteger(L, GetEditor(L)->CurrentBufferId());
    return 1;
}

// mep.participant_set(id, name, buffer_id, row, col [, status]): upserts a
// synthetic local participant -- e.g. a Lua-driven AI stream -- so it gets
// the same tab-bar chip + in-buffer robot cursor a real connected mep-agent
// gets via agent_rpc.cpp. row/col are 1-indexed like mep.cursor()/
// mep.set_cursor(). `status` is optional, same vocabulary as a real agent's
// (""/"idle"/"thinking"/"writing"/"awaiting_input"/"done").
/**
 * @brief Implements mep.participant_set(id, name, buffer_id, row, col [, status]): upserts a synthetic local participant's tab-bar chip and in-buffer cursor.
 * @param L Lua state; args are id, name, buffer_id, 1-indexed row, 1-indexed col, and an optional status string.
 * @return Number of values pushed (0).
 */
int l_participant_set(lua_State *L) {
    const char *id = luaL_checkstring(L, 1);
    const char *name = luaL_checkstring(L, 2);
    int buffer_id = static_cast<int>(luaL_checkinteger(L, 3));
    int row = static_cast<int>(luaL_checkinteger(L, 4)) - 1;
    int col = static_cast<int>(luaL_checkinteger(L, 5)) - 1;
    std::string status;
    if (lua_gettop(L) >= 6 && lua_isstring(L, 6)) status = lua_tostring(L, 6);
    GetEditor(L)->SetLocalParticipant(id, name, buffer_id, row, col, status);
    return 0;
}

// mep.participant_clear(id): removes a participant added via
// mep.participant_set (e.g. once an AI stream finishes or is cancelled).
/**
 * @brief Implements mep.participant_clear(id): removes a previously-added synthetic local participant.
 * @param L Lua state; arg 1 is the participant id.
 * @return Number of values pushed (0).
 */
int l_participant_clear(lua_State *L) {
    const char *id = luaL_checkstring(L, 1);
    GetEditor(L)->ClearLocalParticipant(id);
    return 0;
}

// mep.participants() -> array of {id=, name=, kind='human'|'agent',
// buffer_id=, row=, col= (1-indexed, only when has_location), has_location=,
// status=, terminal_buffer_id=} -- the same Editor::Participants() snapshot
// the tab-bar chips draw from (collab peers, socket-connected mep-agents,
// and mep.participant_set locals alike). A fresh pull each call, so poll
// it (mep.on_frame with a change hash, the way the AI-agents sidebar in
// kBuiltinAiTerminal does) rather than expecting an event.
/**
 * @brief Implements mep.participants(): lists every current participant (human collaborators, connected agents, synthetic locals).
 * @param L Lua state.
 * @return Number of values pushed (1: array of participant tables).
 */
int l_participants(lua_State *L) {
    std::vector<Editor::ParticipantInfo> parts = GetEditor(L)->Participants();
    lua_createtable(L, static_cast<int>(parts.size()), 0);
    for (size_t i = 0; i < parts.size(); i++) {
        const Editor::ParticipantInfo &p = parts[i];
        lua_createtable(L, 0, 9);
        lua_pushlstring(L, p.id.data(), p.id.size());
        lua_setfield(L, -2, "id");
        lua_pushlstring(L, p.name.data(), p.name.size());
        lua_setfield(L, -2, "name");
        lua_pushstring(L, p.kind == Editor::ParticipantKind::Agent ? "agent" : "human");
        lua_setfield(L, -2, "kind");
        lua_pushinteger(L, p.buffer_id);
        lua_setfield(L, -2, "buffer_id");
        lua_pushboolean(L, p.has_location);
        lua_setfield(L, -2, "has_location");
        if (p.has_location) {
            lua_pushinteger(L, p.row + 1);
            lua_setfield(L, -2, "row");
            lua_pushinteger(L, p.col + 1);
            lua_setfield(L, -2, "col");
        }
        lua_pushlstring(L, p.status.data(), p.status.size());
        lua_setfield(L, -2, "status");
        lua_pushinteger(L, p.terminal_buffer_id);
        lua_setfield(L, -2, "terminal_buffer_id");
        lua_rawseti(L, -2, static_cast<int>(i + 1));
    }
    return 1;
}

/**
 * @brief Implements mep.insert_text(text): inserts text at the cursor position.
 * @param L Lua state; arg 1 is the text to insert.
 * @return Number of values pushed (0).
 */
int l_insert_text(lua_State *L) {
    size_t len = 0;
    const char *s = luaL_checklstring(L, 1, &len);
    GetEditor(L)->InsertTextForLua(std::string(s, len));
    return 0;
}

// mep.clipboard_get() -> text: the system clipboard's current text ("" if
// empty/unavailable -- see Editor::SystemClipboardRead for the wasm
// caveats). mep.clipboard_set(text): copies text to the system clipboard.
// Deliberately *not* routed through the unnamed register: these are the
// raw clipboard for scripts that want it (e.g. a "copy file path" command),
// and leave mep's own registers untouched.
/**
 * @brief Implements mep.clipboard_get(): returns the system clipboard's text.
 * @param L Lua state; no args.
 * @return Number of values pushed (1: the clipboard text, "" if none).
 */
int l_clipboard_get(lua_State *L) {
    std::string text = GetEditor(L)->SystemClipboardRead();
    lua_pushlstring(L, text.data(), text.size());
    return 1;
}

/**
 * @brief Implements mep.clipboard_set(text): copies text to the system clipboard.
 * @param L Lua state; arg 1 is the text.
 * @return Number of values pushed (0).
 */
int l_clipboard_set(lua_State *L) {
    size_t len = 0;
    const char *s = luaL_checklstring(L, 1, &len);
    GetEditor(L)->SystemClipboardWrite(std::string(s, len));
    return 0;
}

// mep.visual_change(): the Lua equivalent of pressing "c" on the current
// Visual selection -- deletes it (with the same undo/register semantics
// as any other change) and leaves the cursor, in Insert mode, at the
// deletion point, ready for mep.insert_text to stream a replacement in.
/**
 * @brief Implements mep.visual_change(): deletes the current Visual selection and enters Insert mode at the deletion point, like pressing "c".
 * @param L Lua state.
 * @return Number of values pushed (0).
 */
int l_visual_change(lua_State *L) {
    GetEditor(L)->ChangeVisualSelectionForLua();
    return 0;
}

// mep.enter_normal(): the Lua equivalent of pressing <Esc> -- returns to
// Normal mode from Insert or Visual.
/**
 * @brief Implements mep.enter_normal(): returns to Normal mode from Insert or Visual, like pressing Escape.
 * @param L Lua state.
 * @return Number of values pushed (0).
 */
int l_enter_normal(lua_State *L) {
    GetEditor(L)->EnterNormalForLua();
    return 0;
}

// mep.enter_insert(): the Lua equivalent of pressing "i" -- pushes one
// undo checkpoint and enters Insert mode. Used by speech-to-text so a
// streamed-in transcript behaves like typed text (one undo step per
// dictation) when the buffer wasn't already in Insert mode.
/**
 * @brief Implements mep.enter_insert(): pushes an undo checkpoint and enters Insert mode, like pressing "i".
 * @param L Lua state.
 * @return Number of values pushed (0).
 */
int l_enter_insert(lua_State *L) {
    GetEditor(L)->EnterInsertForLua();
    return 0;
}

// mep.is_insert_mode() -> true while Mode::Insert is active.
/**
 * @brief Implements mep.is_insert_mode(): reports whether Insert mode is currently active.
 * @param L Lua state.
 * @return Number of values pushed (1: true if in Insert mode).
 */
int l_is_insert_mode(lua_State *L) {
    lua_pushboolean(L, GetEditor(L)->IsInsertModeForLua());
    return 1;
}

// mep.stt_set_recording(bool): sets the tab bar's speech-to-text
// recording indicator on/off -- purely a display flag, see
// Editor::stt_recording_'s own comment; the recording process itself is
// entirely Lua/job-driven (mep.stt_toggle).
/**
 * @brief Implements mep.stt_set_recording(bool): sets the tab bar's speech-to-text recording indicator.
 * @param L Lua state; arg 1 is the boolean recording state.
 * @return Number of values pushed (0).
 */
int l_stt_set_recording(lua_State *L) {
    GetEditor(L)->SetSttRecording(lua_toboolean(L, 1));
    return 0;
}

// mep.notify(msg [, level]): level is "debug"/"info"(default)/"warn"/
// "error". Single choke point for the whole app's messages (Phase 6) --
// feeds a persistent history entry (badged on the tab bar's Notifications
// button until viewed), still updates the status line the way this always
// has, and pops a toast only at or above mep.notify_toast_level's
// threshold (warn by default).
/**
 * @brief Implements mep.notify(msg [, level]): records a notification in the history (badging the Notifications button) and the status line; warn/error (see mep.notify_toast_level) also pop a toast.
 * @param L Lua state; arg 1 is the message text, optional arg 2 is the level ("debug"/"info"/"warn"/"error", default "info").
 * @return Number of values pushed (0).
 */
int l_notify(lua_State *L) {
    size_t len = 0;
    const char *s = luaL_checklstring(L, 1, &len);
    Editor::NotifyLevel level = Editor::NotifyLevel::Info;
    if (lua_gettop(L) >= 2 && lua_isstring(L, 2)) {
        std::string lvl = lua_tostring(L, 2);
        if (lvl == "error") level = Editor::NotifyLevel::Error;
        else if (lvl == "warn") level = Editor::NotifyLevel::Warn;
        else if (lvl == "debug") level = Editor::NotifyLevel::Debug;
    }
    GetEditor(L)->Notify(std::string(s, len), level);
    return 0;
}

// mep.notify_toast_level([level]): the lowest level that still pops a
// toast -- "debug"/"info"/"warn"(default)/"error", or "none" to keep every
// message in the history + status line only. Returns the level in force
// (after applying the argument, if one was given), so a bare call reads it.
/**
 * @brief Implements mep.notify_toast_level([level]): sets (when given "debug"/"info"/"warn"/"error"/"none") and returns the lowest notification level that pops a toast; lower levels only reach the history and status line.
 * @param L Lua state; optional arg 1 is the new threshold name.
 * @return Number of values pushed (1): the threshold name now in force.
 */
int l_notify_toast_level(lua_State *L) {
    Editor *ed = GetEditor(L);
    if (lua_gettop(L) >= 1 && !lua_isnil(L, 1)) {
        std::string lvl = luaL_checkstring(L, 1);
        if (lvl == "none" || lvl == "off") ed->SetNotifyToastMinLevel(std::nullopt);
        else if (lvl == "error") ed->SetNotifyToastMinLevel(Editor::NotifyLevel::Error);
        else if (lvl == "warn") ed->SetNotifyToastMinLevel(Editor::NotifyLevel::Warn);
        else if (lvl == "info") ed->SetNotifyToastMinLevel(Editor::NotifyLevel::Info);
        else if (lvl == "debug") ed->SetNotifyToastMinLevel(Editor::NotifyLevel::Debug);
        else return luaL_error(L, "mep.notify_toast_level: expected debug/info/warn/error/none, got '%s'", lvl.c_str());
    }
    std::optional<Editor::NotifyLevel> cur = ed->NotifyToastMinLevel();
    const char *name = !cur                                      ? "none"
                       : *cur == Editor::NotifyLevel::Error ? "error"
                       : *cur == Editor::NotifyLevel::Warn  ? "warn"
                       : *cur == Editor::NotifyLevel::Info  ? "info"
                                                            : "debug";
    lua_pushstring(L, name);
    return 1;
}

// mep.notify_unread(): how many info-or-higher notifications arrived since
// the Notifications panel was last viewed -- the number behind the badge
// on the tab bar's bell -- plus the highest level among them.
/**
 * @brief Implements mep.notify_unread(): returns the count of notifications not yet viewed in the Notifications panel and the highest level among them ("debug" when none).
 * @param L Lua state.
 * @return Number of values pushed (2): the unread count and the highest unread level name.
 */
int l_notify_unread(lua_State *L) {
    Editor *ed = GetEditor(L);
    lua_pushinteger(L, ed->UnreadNotifyCount());
    Editor::NotifyLevel top = ed->UnreadNotifyMaxLevel();
    lua_pushstring(L, top == Editor::NotifyLevel::Error  ? "error"
                      : top == Editor::NotifyLevel::Warn ? "warn"
                      : top == Editor::NotifyLevel::Info ? "info"
                                                         : "debug");
    return 2;
}

/**
 * @brief Implements mep.quit(): requests that the editor exit.
 * @param L Lua state.
 * @return Number of values pushed (0).
 */
int l_quit(lua_State *L) {
    GetEditor(L)->RequestQuit();
    return 0;
}

// mep.command(name, fn): defines a ":name" ex-command implemented in Lua.
/**
 * @brief Implements mep.command(name, fn): registers a Lua function as a ":name" ex-command.
 * @param L Lua state; arg 1 is the command name, arg 2 the callback function.
 * @return Number of values pushed (0).
 */
int l_command(lua_State *L) {
    const char *name = luaL_checkstring(L, 1);
    luaL_checktype(L, 2, LUA_TFUNCTION);
    lua_pushvalue(L, 2);
    int ref = luaL_ref(L, LUA_REGISTRYINDEX);
    GetEditor(L)->RegisterLuaCommand(name, ref);
    return 0;
}

// mep.map(mode, key, fn, opts): binds a single key in normal ("n") or
// visual ("v"/"V") mode to a Lua function. Overrides the builtin for that
// key -- unless fn returns exactly `false`, which hands that keypress back
// to the builtin (a binding that only means something in some buffers,
// like mepml's `=`). `opts` is optional: {desc = "..."} records a human-readable
// description (Editor::AllMappingDescriptions()) for the help picker's
// keybinding introspection (NVIM_PARITY_PLAN.md Phase 25) -- mirrors
// mep.leader_map's own (positional, not opts-table) description arg;
// opts here since mep.map already has 3 positional args and more optional
// fields are plausible later, unlike leader_map's fixed shape.
/**
 * @brief Implements mep.map(mode, key, fn, opts): binds a key in Normal or Visual mode to a Lua function, optionally recording a description for the help picker.
 * @param L Lua state; arg 1 is the mode string ("n"/"v"/"V"), arg 2 the key, arg 3 the callback function, optional arg 4 a table with a "desc" field.
 * @return Number of values pushed (0).
 */
int l_map(lua_State *L) {
    const char *mode_str = luaL_checkstring(L, 1);
    const char *key = luaL_checkstring(L, 2);
    luaL_checktype(L, 3, LUA_TFUNCTION);
    lua_pushvalue(L, 3);
    int ref = luaL_ref(L, LUA_REGISTRYINDEX);
    std::string description;
    if (lua_gettop(L) >= 4 && lua_istable(L, 4)) {
        lua_getfield(L, 4, "desc");
        if (lua_isstring(L, -1)) description = lua_tostring(L, -1);
        lua_pop(L, 1);
    }
    Mode mode = (mode_str[0] == 'v' || mode_str[0] == 'V') ? Mode::Visual : Mode::Normal;
    GetEditor(L)->RegisterLuaMapping(mode, std::string(key), ref, description);
    return 0;
}

// mep.mapping_descriptions() -> array of {mode=, key=, desc=} for every
// mep.map() binding that was given an opts.desc -- what the help picker's
// keybinding introspection (NVIM_PARITY_PLAN.md Phase 25) reads to list
// "what does this key do" instead of just "what commands exist" (see
// kBuiltinDocs's mep.keymaps() picker in main.cpp, the consumer this
// registry was originally built for but went unconsumed until now).
/**
 * @brief Implements mep.mapping_descriptions(): lists every mep.map() binding that was given an opts.desc.
 * @param L Lua state.
 * @return Number of values pushed (1: array of {mode=, key=, desc=} tables).
 */
int l_mapping_descriptions(lua_State *L) {
    std::vector<Editor::MappingDescription> descs = GetEditor(L)->AllMappingDescriptions();
    lua_createtable(L, static_cast<int>(descs.size()), 0);
    for (size_t i = 0; i < descs.size(); i++) {
        lua_createtable(L, 0, 3);
        lua_pushlstring(L, &descs[i].mode, 1);
        lua_setfield(L, -2, "mode");
        lua_pushlstring(L, descs[i].key.data(), descs[i].key.size());
        lua_setfield(L, -2, "key");
        lua_pushlstring(L, descs[i].description.data(), descs[i].description.size());
        lua_setfield(L, -2, "desc");
        lua_rawseti(L, -2, static_cast<int>(i + 1));
    }
    return 1;
}

// mep.leader_bindings() -> array of {seq=, desc=} for every mep.leader_map()
// registration, unfiltered by whichkey's own currently-typed prefix (unlike
// the transient WhichKey overlay, which only ever shows matches for
// whatever prefix is typed so far). The leader-sequence half of what
// mep.keymaps() (kBuiltinDocs, main.cpp) lists, alongside
// mep.mapping_descriptions()'s plain mep.map() side above.
/**
 * @brief Implements mep.leader_bindings(): lists every mep.leader_map() registration, unfiltered by any currently-typed prefix.
 * @param L Lua state.
 * @return Number of values pushed (1: array of {seq=, desc=} tables).
 */
int l_leader_bindings(lua_State *L) {
    std::vector<WhichKeyBinding> bindings = GetEditor(L)->AllWhichKeyBindings();
    lua_createtable(L, static_cast<int>(bindings.size()), 0);
    for (size_t i = 0; i < bindings.size(); i++) {
        lua_createtable(L, 0, 2);
        // Display form: Enter comes back as "<CR>", the same spelling
        // mep.leader_map accepted it in.
        std::string seq = Editor::WhichKeySequenceDisplay(bindings[i].sequence);
        lua_pushlstring(L, seq.data(), seq.size());
        lua_setfield(L, -2, "seq");
        lua_pushlstring(L, bindings[i].description.data(), bindings[i].description.size());
        lua_setfield(L, -2, "desc");
        lua_rawseti(L, -2, static_cast<int>(i + 1));
    }
    return 1;
}

// mep.map_mod1(key, fn, repeat?, mode?): binds a single letter key under the mod1
// modifier (see mep.set_mod1), globally across all modes. `key` is a bare
// letter ("h") for mod1+letter, or "S-"/"C-" prefixed ("S-h", "C-h") for
// mod1+Shift+letter / mod1+Ctrl+letter. Two non-letter keys are also
// recognized, each its own special case in HandleMod1Shortcuts since
// neither falls in the A-Z scan the letter case uses: "Tab"/"S-Tab", and
// "CR"/"S-CR" (Enter -- no Ctrl variant, matching Tab). Overrides any
// prior mapping for that exact key, including the startup defaults.
//
// `repeat` (default false) lets holding the key keep re-firing it at the OS
// key-repeat rate instead of only on the initial press -- most mod1 actions
// (split, close buffer, popout toggle, ...) would misbehave if held (e.g.
// spawning a stack of splits, or flickering a toggle), so this defaults
// off; resize_pane's S-h/j/k/l bindings below are the one default case
// that opts in, matching how holding plain h/j/k/l already repeats in a
// buffer.
//
// `mode` (optional) of "n" restricts the binding to Normal mode: in any
// other mode the key passes through as if unbound (mod1+b's border toggle).
/**
 * @brief Implements mep.map_mod1(key, fn, repeat?, mode?): binds a single letter key (or "Tab"/"S-Tab"/"CR"/"S-CR") under the mod1 modifier, globally across all modes unless mode is "n".
 * @param L Lua state; arg 1 is the key, arg 2 the callback function, arg 3 (optional, default false) whether holding the key repeats it, arg 4 (optional) "n" to fire only in Normal mode.
 * @return Number of values pushed (0).
 */
int l_map_mod1(lua_State *L) {
    const char *key = luaL_checkstring(L, 1);
    luaL_checktype(L, 2, LUA_TFUNCTION);
    bool repeat = lua_toboolean(L, 3) != 0;
    const char *mode = luaL_optstring(L, 4, "");
    bool normal_only = mode[0] == 'n';
    lua_pushvalue(L, 2);
    int ref = luaL_ref(L, LUA_REGISTRYINDEX);
    GetEditor(L)->RegisterMod1Mapping(key, ref, repeat, normal_only);
    return 0;
}

// mep.map_g(key, fn): binds a single letter key after a leading "g" in
// Normal mode (e.g. "d" for "gd") to a Lua callback -- for g-prefixed
// actions mep's own built-in motions don't already claim (gg/ge/gE/gu/
// gU/gJ/gv). A bare mep.map only ever sees a single already-unprefixed
// keystroke, so it can't reach anything typed after a pending "g" the
// way this can. Fires as a freestanding action, never composed with a
// pending operator (see Editor::DispatchNormalKey's own comment on why:
// unlike gg/ge/gE, a Lua-side g-action -- e.g. an LSP goto-definition --
// can't resolve a target position synchronously for ApplyOperator).
/**
 * @brief Implements mep.map_g(key, fn): binds a Lua callback to a key following a leading "g" in Normal mode.
 * @param L Lua state; arg 1 is the key following "g", arg 2 the callback function.
 * @return Number of values pushed (0).
 */
int l_map_g(lua_State *L) {
    const char *key = luaL_checkstring(L, 1);
    luaL_checktype(L, 2, LUA_TFUNCTION);
    lua_pushvalue(L, 2);
    int ref = luaL_ref(L, LUA_REGISTRYINDEX);
    GetEditor(L)->RegisterGMapping(key, ref);
    return 0;
}

// mep.map_g_visual(key, fn): same as mep.map_g, but for Visual mode's own
// separate g-prefix dispatch (DispatchVisualKey) instead of Normal's --
// the two never share a table, so e.g. "gl" can mean something different
// (or nothing) in Visual mode than it does in Normal mode.
/**
 * @brief Implements mep.map_g_visual(key, fn): binds a Lua callback to a key following a leading "g" in Visual mode.
 * @param L Lua state; arg 1 is the key following "g", arg 2 the callback function.
 * @return Number of values pushed (0).
 */
int l_map_g_visual(lua_State *L) {
    const char *key = luaL_checkstring(L, 1);
    luaL_checktype(L, 2, LUA_TFUNCTION);
    lua_pushvalue(L, 2);
    int ref = luaL_ref(L, LUA_REGISTRYINDEX);
    GetEditor(L)->RegisterVisualGMapping(key, ref);
    return 0;
}

// mep.map_bracket_prev(key, fn) / mep.map_bracket_next(key, fn): same
// shape as mep.map_g, but for a leading "[" / "]" instead of "g" (e.g.
// "e" for "[e"/"]e" LSP diagnostic navigation) -- mep has no built-in
// bracket motion of its own beyond the unrelated i[/a[ text objects, so
// there's nothing these could collide with.
/**
 * @brief Implements mep.map_bracket_prev(key, fn): binds a Lua callback to a key following a leading "[" in Normal mode.
 * @param L Lua state; arg 1 is the key following "[", arg 2 the callback function.
 * @return Number of values pushed (0).
 */
int l_map_bracket_prev(lua_State *L) {
    const char *key = luaL_checkstring(L, 1);
    luaL_checktype(L, 2, LUA_TFUNCTION);
    lua_pushvalue(L, 2);
    int ref = luaL_ref(L, LUA_REGISTRYINDEX);
    GetEditor(L)->RegisterBracketPrevMapping(key, ref);
    return 0;
}

/**
 * @brief Implements mep.map_bracket_next(key, fn): binds a Lua callback to a key following a leading "]" in Normal mode.
 * @param L Lua state; arg 1 is the key following "]", arg 2 the callback function.
 * @return Number of values pushed (0).
 */
int l_map_bracket_next(lua_State *L) {
    const char *key = luaL_checkstring(L, 1);
    luaL_checktype(L, 2, LUA_TFUNCTION);
    lua_pushvalue(L, 2);
    int ref = luaL_ref(L, LUA_REGISTRYINDEX);
    GetEditor(L)->RegisterBracketNextMapping(key, ref);
    return 0;
}

// mep.set_mod1(name): "alt" (default), "ctrl", "shift", or "super".
/**
 * @brief Implements mep.set_mod1(name): selects which physical modifier key acts as "mod1" for mep.map_mod1 bindings.
 * @param L Lua state; arg 1 is the modifier name ("alt", "ctrl", "shift", or "super").
 * @return Number of values pushed (0).
 */
int l_set_mod1(lua_State *L) {
    const char *name = luaL_checkstring(L, 1);
    GetEditor(L)->SetMod1(name);
    return 0;
}

// mep.mod1_name() -> "Alt"/"Ctrl"/"Shift"/"Super", whichever mep.set_mod1
// last selected. For anything that has to *name* the modifier in text the
// user reads (the keymaps picker's bare-mod1-tap row) rather than act on
// it -- hardcoding "Alt" there would lie to anyone who rebound it.
/**
 * @brief Implements mep.mod1_name(): returns the display name of whichever modifier is currently mod1.
 * @param L Lua state.
 * @return Number of values pushed (1: the modifier's name).
 */
int l_mod1_name(lua_State *L) {
    lua_pushstring(L, GetEditor(L)->Mod1Name().c_str());
    return 1;
}

// mep.nav_pane(direction): moves focus to the pane best positioned
// "left"/"down"/"up"/"right" of the active one; a no-op if there's none.
/**
 * @brief Implements mep.nav_pane(direction): moves focus to the neighboring pane in the given direction, if any.
 * @param L Lua state; arg 1 is the direction ("left"/"down"/"up"/"right").
 * @return Number of values pushed (0).
 */
int l_nav_pane(lua_State *L) {
    const char *dir = luaL_checkstring(L, 1);
    GetEditor(L)->NavigatePaneDirection(dir);
    return 0;
}

// mep.focus_top_left_pane(): moves focus to the topmost, then leftmost,
// pane in the active tab's split layout -- used by the file tree so a
// click always opens near the tree rather than in whatever pane was last
// active before the sidebar took focus.
/**
 * @brief Implements mep.focus_top_left_pane(): moves focus to the topmost, then leftmost, pane in the active tab's split layout.
 * @param L Lua state.
 * @return Number of values pushed (0).
 */
int l_focus_top_left_pane(lua_State *L) {
    GetEditor(L)->FocusTopLeftPane();
    return 0;
}

// mep.resize_pane(direction, step?): moves the split boundary between the
// active pane and its neighbor "left"/"down"/"up"/"right" by `step` (a
// 0..1 fraction of the split's extent, defaults to 5% if omitted).
/**
 * @brief Implements mep.resize_pane(direction, step?): moves the split boundary between the active pane and its neighbor.
 * @param L Lua state; arg 1 is the direction ("left"/"down"/"up"/"right"), optional arg 2 the 0..1 step fraction (default 5%).
 * @return Number of values pushed (0).
 */
int l_resize_pane(lua_State *L) {
    const char *dir = luaL_checkstring(L, 1);
    float step = static_cast<float>(luaL_optnumber(L, 2, 0.0));
    GetEditor(L)->ResizeActivePane(dir, step);
    return 0;
}

// mep.pane_set_share(fraction): sets the active pane's share of its
// immediate parent split to an absolute 0..1 fraction, rather than nudging
// it by a step like mep.resize_pane -- only meaningful when that parent
// has exactly two children. Used by the built-in project_open to give the
// readme pane ~2/3 of the height and the terminal pane the rest.
/**
 * @brief Implements mep.pane_set_share(fraction): sets the active pane's share of its parent split to an absolute fraction.
 * @param L Lua state; arg 1 is the 0..1 share fraction.
 * @return Number of values pushed (0).
 */
int l_pane_set_share(lua_State *L) {
    float fraction = static_cast<float>(luaL_checknumber(L, 1));
    GetEditor(L)->SetActivePaneShare(fraction);
    return 0;
}

// mep.current_tab_id() -> the active tab's stable id (Tab::id) -- unlike
// its index, unchanged by :tabdelete/:tabnew around it, so a script can
// key per-tab state on it (kBuiltinTabTerminal's tab -> terminal map).
/**
 * @brief Implements mep.current_tab_id(): returns the active tab's stable id.
 * @param L Lua state.
 * @return Number of values pushed (1: the tab id).
 */
int l_current_tab_id(lua_State *L) {
    lua_pushinteger(L, GetEditor(L)->ActiveTabId());
    return 1;
}

// mep.current_pane_id() -> the focused pane's id in the active tab; pair
// with mep.pane_focus(id) to come back to it after a split/close moved
// focus elsewhere.
/**
 * @brief Implements mep.current_pane_id(): returns the active pane's id.
 * @param L Lua state.
 * @return Number of values pushed (1: the pane id).
 */
int l_current_pane_id(lua_State *L) {
    lua_pushinteger(L, GetEditor(L)->ActivePaneId());
    return 1;
}

// mep.pane_focus(pane_id) -> bool: focuses that pane of the active tab
// (Editor::FocusPaneById, the same jump a header click makes); false, and
// a no-op, if no such pane exists in this tab any more.
/**
 * @brief Implements mep.pane_focus(pane_id): focuses a pane of the active tab by id.
 * @param L Lua state; arg 1 is the pane id.
 * @return Number of values pushed (1: true if the pane exists and is now focused).
 */
int l_pane_focus(lua_State *L) {
    int pane_id = static_cast<int>(luaL_checkinteger(L, 1));
    lua_pushboolean(L, GetEditor(L)->FocusPaneByIdForLua(pane_id));
    return 1;
}

// mep.pane_split_bottom(buffer_id?, share?): opens a new full-width pane
// along the bottom of the active tab (vim's `:botright split`, Editor::
// SplitTabBottom) showing buffer_id -- the current buffer when nil, the
// same way a bare `:split` duplicates it -- focused, taking `share`
// (default 0.3) of the tab's height. Unlike `:split`, the new pane spans
// the whole tab even when the focused pane sits inside a vsplit.
/**
 * @brief Implements mep.pane_split_bottom(buffer_id?, share?): opens and focuses a full-width bottom pane in the active tab.
 * @param L Lua state; optional arg 1 the buffer to show (default: the current buffer), optional arg 2 its height share (default 0.3).
 * @return Number of values pushed (0).
 */
int l_pane_split_bottom(lua_State *L) {
    Editor *ed = GetEditor(L);
    int buffer_id = lua_isnoneornil(L, 1) ? ed->CurrentBufferId() : static_cast<int>(luaL_checkinteger(L, 1));
    float share = static_cast<float>(luaL_optnumber(L, 2, 0.3));
    ed->SplitTabBottom(buffer_id, share);
    return 0;
}

// mep.pane_split_left(buffer_id?, share?): opens a new full-height pane
// along the left of the active tab (Editor::SplitTabLeft), the mirror
// image of mep.pane_split_bottom above -- same "the current buffer when
// nil" and "spans the whole tab even when the focused pane sits inside a
// split" behavior, just along the left edge instead of the bottom.
/**
 * @brief Implements mep.pane_split_left(buffer_id?, share?): opens and focuses a full-height left pane in the active tab.
 * @param L Lua state; optional arg 1 the buffer to show (default: the current buffer), optional arg 2 its width share (default 0.3).
 * @return Number of values pushed (0).
 */
int l_pane_split_left(lua_State *L) {
    Editor *ed = GetEditor(L);
    int buffer_id = lua_isnoneornil(L, 1) ? ed->CurrentBufferId() : static_cast<int>(luaL_checkinteger(L, 1));
    float share = static_cast<float>(luaL_optnumber(L, 2, 0.3));
    ed->SplitTabLeft(buffer_id, share);
    return 0;
}

// mep.pane_split_right(buffer_id?, share?): mep.pane_split_left's exact
// mirror image (Editor::SplitTabRight) -- same "the current buffer when
// nil" and "spans the whole tab even when the focused pane sits inside a
// split" behavior, just along the right edge instead of the left.
/**
 * @brief Implements mep.pane_split_right(buffer_id?, share?): opens and focuses a full-height right pane in the active tab.
 * @param L Lua state; optional arg 1 the buffer to show (default: the current buffer), optional arg 2 its width share (default 0.3).
 * @return Number of values pushed (0).
 */
int l_pane_split_right(lua_State *L) {
    Editor *ed = GetEditor(L);
    int buffer_id = lua_isnoneornil(L, 1) ? ed->CurrentBufferId() : static_cast<int>(luaL_checkinteger(L, 1));
    float share = static_cast<float>(luaL_optnumber(L, 2, 0.3));
    ed->SplitTabRight(buffer_id, share);
    return 0;
}

// mep.vsplit_right(path): opens `path` in a new vertical-split pane to
// the RIGHT of the focused one (focused afterward) -- the mirror image
// of a bare `:vsplit path`/mep.cmd('vsplit') (which, matching vim's own
// default splitright=off, opens to the left). No ex-command/`:` spelling
// of this exists since nothing else in mep needs it today; added for the
// org-mode Run button's output preview (kBuiltinRunButton, main.cpp),
// which reads left-to-right (source on the left, result on the right)
// better than vim's own split default gives it for free.
/**
 * @brief Implements mep.vsplit_right(path): opens path in a new vertical split to the right of the focused pane.
 * @param L Lua state; arg 1 is the file path to open in the new pane.
 * @return Number of values pushed (0).
 */
int l_vsplit_right(lua_State *L) {
    const char *path = luaL_checkstring(L, 1);
    GetEditor(L)->SplitPaneRight(path);
    return 0;
}

// mep.split_below(path?): opens `path` (or duplicates the current buffer,
// like a bare `:split`, when omitted) in a new horizontal-split pane
// below the focused one -- the mirror image of mep.vsplit_right above,
// one axis over.
/**
 * @brief Implements mep.split_below(path?): opens a new horizontal split below the focused pane.
 * @param L Lua state; optional arg 1 the file path to open (default: duplicate the current buffer).
 * @return Number of values pushed (0).
 */
int l_split_below(lua_State *L) {
    const char *path = luaL_optstring(L, 1, "");
    GetEditor(L)->SplitPaneBelow(path);
    return 0;
}

// mep.tab_new(buffer_id?): opens a new tab page showing an existing
// buffer (the current one when nil) -- `:tabnew` without a path would
// create a throwaway empty buffer first. The Buffers picker's C-t.
/**
 * @brief Implements mep.tab_new(buffer_id?): opens and focuses a new tab page showing an existing buffer.
 * @param L Lua state; optional arg 1 the buffer to show (default: the current buffer).
 * @return Number of values pushed (0).
 */
int l_tab_new(lua_State *L) {
    Editor *ed = GetEditor(L);
    int buffer_id = lua_isnoneornil(L, 1) ? ed->CurrentBufferId() : static_cast<int>(luaL_checkinteger(L, 1));
    ed->TabNewWithBuffer(buffer_id);
    return 0;
}

// mep.cmd(str): runs str as if typed after ":" and Enter pressed. General
// escape hatch for Lua to drive any ex-command (":vsplit", ":w", ...).
/**
 * @brief Implements mep.cmd(str): runs str as if typed after ":" and Enter were pressed.
 * @param L Lua state; arg 1 is the ex-command string.
 * @return Number of values pushed (0).
 */
int l_cmd(lua_State *L) {
    size_t len = 0;
    const char *s = luaL_checklstring(L, 1, &len);
    GetEditor(L)->RunCommand(std::string(s, len));
    return 0;
}

// mep.pdf_note_latex_done(key, png): async callback (from kBuiltinPdfAnnot's
// mep_pdf_note_latex) recording that a PDF sticky-note's LaTeX has finished
// rendering to `png`; main.cpp's margin-note draw polls Editor::PdfNoteLatexPng.
int l_pdf_note_latex_done(lua_State *L) {
    const char *key = luaL_checkstring(L, 1);
    const char *png = luaL_checkstring(L, 2);
    GetEditor(L)->SetPdfNoteLatexPng(key, png);
    return 0;
}

// mep.open(path): opens `path` in its default view -- for an .html/.htm
// file, that's the rendered :Browse viewer, not plain text (Editor::
// LoadFile's own force_text comment). Every picker/sidebar/LSP jump that
// just wants to "open this file" (file tree, find_files, buffers,
// live_grep, LSP goto/references, todos, git status, roam, leetcode)
// calls this instead of mep.cmd('e ' .. path), so the literal `:e`/
// `:edit` ex-command can stay the one deliberate force-text escape hatch
// without every other open path inheriting it too.
/**
 * @brief Implements mep.open(path): opens a file in its default view (e.g. the rendered viewer for HTML rather than plain text).
 * @param L Lua state; arg 1 is the path to open.
 * @return Number of values pushed (0).
 */
int l_open(lua_State *L) {
    size_t len = 0;
    const char *s = luaL_checklstring(L, 1, &len);
    GetEditor(L)->LoadFile(std::string(s, len));
    return 0;
}

// mep.pick_pane_open(path): like mep.open, but when the active tab has more
// than one candidate pane to host the file, first lets the user choose
// which window it opens in -- each candidate window gets a big centered
// letter (a, b, c ... in split order) and pressing it opens `path` there
// (main.cpp's pane picker, armed via Editor::RequestPanePick right after
// this frame's HandleInput). One candidate opens immediately with no
// prompt; none falls back to opening in the current pane. The file tree's
// Enter-on-a-file uses this so a file no longer always lands in one fixed
// default pane.
/**
 * @brief Implements mep.pick_pane_open(path): opens a file, prompting for the destination window when several exist.
 * @param L Lua state; arg 1 is the file path to open.
 * @return Number of values pushed (0).
 */
int l_pick_pane_open(lua_State *L) {
    size_t len = 0;
    const char *s = luaL_checklstring(L, 1, &len);
    GetEditor(L)->RequestPanePick(std::string(s, len));
    return 0;
}

// mep.sidebar_default_cols(fraction?): character-column width equal to
// `fraction` (0..1, default 0.2) of the current window's pixel width --
// lets a sidebar's opening size scale with the window instead of being a
// hardcoded column count that grows awkwardly wide/narrow as the font size
// changes (see mep.tree_refresh's mep.sidebar_create call).
/**
 * @brief Implements mep.sidebar_default_cols(fraction?): computes a character-column width equal to a fraction of the window's pixel width.
 * @param L Lua state; optional arg 1 is the 0..1 fraction of window width (default 0.2).
 * @return Number of values pushed (1: the column count, at least 10).
 */
int l_sidebar_default_cols(lua_State *L) {
    double frac = luaL_optnumber(L, 1, 0.2);
    float char_width = GetCharWidthPx();
    int cols = 34;
    if (char_width > 0.0f) {
        cols = static_cast<int>((static_cast<double>(gfx::GetScreenWidth()) * frac) / static_cast<double>(char_width));
    }
    lua_pushinteger(L, std::max(cols, 10));
    return 1;
}

// mep.terminal_here(args?): like `:terminal args`, but attaches the shell to
// the currently active pane instead of splitting -- for scripts that already
// arranged the split layout themselves (e.g. the built-in project_open,
// which wants the terminal pane on the bottom rather than :terminal's
// above/left default).
/**
 * @brief Implements mep.terminal_here(args?): attaches a shell to the currently active pane rather than splitting.
 * @param L Lua state; optional arg 1 is the shell command arguments.
 * @return Number of values pushed (0).
 */
int l_terminal_here(lua_State *L) {
    GetEditor(L)->OpenTerminalInPlace(luaL_optstring(L, 1, ""));
    return 0;
}

// mep.terminal_here_argv(argv, title?): like mep.terminal_here, but runs
// `argv` (an array of strings, argv[1] resolved via PATH) directly with
// no `$SHELL -c` wrapper -- for callers whose arguments would otherwise
// need shell quoting (kBuiltinAiTerminal passes a multi-line system
// prompt as one argument). `title` is the buffer tab's label; defaults
// to argv[1].
/**
 * @brief Implements mep.terminal_here_argv(argv, title?): attaches a terminal running `argv` directly (no shell) to the active pane.
 * @param L Lua state; arg 1 is an array of strings (program + arguments), optional arg 2 the tab title.
 * @return Number of values pushed (0).
 */
int l_terminal_here_argv(lua_State *L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    std::vector<std::string> argv;
    lua_Integer n = luaL_len(L, 1);
    for (lua_Integer i = 1; i <= n; i++) {
        lua_rawgeti(L, 1, i);
        if (!lua_isstring(L, -1)) {
            lua_pop(L, 1);
            return luaL_error(L, "terminal_here_argv: argv[%d] is not a string", static_cast<int>(i));
        }
        size_t len = 0;
        const char *s = lua_tolstring(L, -1, &len);
        argv.emplace_back(s, len);
        lua_pop(L, 1);
    }
    if (argv.empty()) return luaL_error(L, "terminal_here_argv: argv is empty");
    GetEditor(L)->OpenTerminalInPlaceArgv(argv, luaL_optstring(L, 2, ""));
    return 0;
}

// mep.is_terminal_buffer(buffer_id) -> bool: true for a real `:terminal`
// buffer (Editor::terminals_), false for anything else -- including a
// mep.term_start-backed Run/REPL output buffer (kBuiltinRun), which is a
// plain buffer Lua renders into and the C++ side never tracks as one.
/**
 * @brief Implements mep.is_terminal_buffer(buffer_id): reports whether a buffer is a real `:terminal` buffer.
 * @param L Lua state; arg 1 is the buffer id.
 * @return Number of values pushed (1: true only for a live `:terminal` buffer).
 */
int l_is_terminal_buffer(lua_State *L) {
    int buffer_id = static_cast<int>(luaL_checkinteger(L, 1));
    lua_pushboolean(L, GetEditor(L)->IsTerminalBuffer(buffer_id));
    return 1;
}

// mep.terminal_write(buffer_id, text) -> bool: writes `text` verbatim
// (no newline appended -- callers wanting one write it themselves, same
// convention as mep.job_write) into a real `:terminal` buffer's own
// PTY. False if `buffer_id` isn't a live terminal.
/**
 * @brief Implements mep.terminal_write(buffer_id, text): writes text verbatim into a live `:terminal` buffer's PTY.
 * @param L Lua state; arg 1 is the terminal buffer id, arg 2 the text to write.
 * @return Number of values pushed (1: false if buffer_id isn't a live terminal).
 */
int l_terminal_write(lua_State *L) {
    int buffer_id = static_cast<int>(luaL_checkinteger(L, 1));
    size_t len = 0;
    const char *s = luaL_checklstring(L, 2, &len);
    lua_pushboolean(L, GetEditor(L)->WriteToTerminalBuffer(buffer_id, std::string(s, len)));
    return 1;
}

// mep.terminal_run_timer(buffer_id [, label]) -> bool: starts the run timer
// on a `:terminal` buffer, for a command the caller has just written to it
// -- the pane shows the elapsed time while a foreground job holds the
// terminal and the total once the shell is back at its prompt. `label` is
// the command. mep.terminal_run_timer(buffer_id, false) removes the readout.
// False if `buffer_id` isn't a live terminal, or on a platform where the
// terminal's foreground can't be observed (Windows, the web build).
/**
 * @brief Implements mep.terminal_run_timer(buffer_id [, label]): starts (or, with false, clears) a terminal's run timer.
 * @param L Lua state; arg 1 is the terminal buffer id, arg 2 an optional label string or false to clear.
 * @return Number of values pushed (1: whether a timer was started).
 */
int l_terminal_run_timer(lua_State *L) {
    int buffer_id = static_cast<int>(luaL_checkinteger(L, 1));
    if (lua_isboolean(L, 2) && !lua_toboolean(L, 2)) {
        GetEditor(L)->TerminalRunTimerClear(buffer_id);
        lua_pushboolean(L, 0);
        return 1;
    }
    size_t len = 0;
    const char *s = luaL_optlstring(L, 2, "", &len);
    lua_pushboolean(L, GetEditor(L)->TerminalRunTimerStart(buffer_id, std::string(s, len)));
    return 1;
}

// mep.terminal_paste(buffer_id, text) -> ok, bracketed: pastes `text` into
// a `:terminal` buffer the way a clipboard paste does -- newlines as CR,
// wrapped in bracketed-paste markers when the child asked for them (DECSET
// 2004) -- and sends no Enter. ok is false if `buffer_id` isn't a live
// terminal; bracketed says whether the markers went out.
/**
 * @brief Implements mep.terminal_paste(buffer_id, text): pastes text into a live `:terminal` buffer, bracketed when the child enabled it.
 * @param L Lua state; arg 1 is the terminal buffer id, arg 2 the text to paste.
 * @return Number of values pushed (2: whether it was written, whether it was bracketed).
 */
int l_terminal_paste(lua_State *L) {
    int buffer_id = static_cast<int>(luaL_checkinteger(L, 1));
    size_t len = 0;
    const char *s = luaL_checklstring(L, 2, &len);
    int r = GetEditor(L)->PasteToTerminalBuffer(buffer_id, std::string(s, len));
    lua_pushboolean(L, r >= 0);
    lua_pushboolean(L, r == 1);
    return 2;
}

// mep.job_start(argv, opts) -> id. `argv` is an array of strings (argv[1]
// is the executable). `opts` (optional table): `cwd`, `on_stdout(line)`,
// `on_stderr(line)`, `on_exit(code)` -- code is -1 if the job was killed
// or never started (missing binary, spawn failure).
/**
 * @brief Implements mep.job_start(argv, opts) -> id: spawns a subprocess and wires its stdout/stderr/exit to optional Lua callbacks.
 * @param L Lua state; arg 1 is an array of argv strings, optional arg 2 a table with cwd/on_stdout/on_stderr/on_exit.
 * @return Number of values pushed (1: the new job's id).
 */
// --- Jupyter notebook (notebook_doc.h / Editor::Notebook*) ------------------
// All operate on the active pane's buffer (what the keybindings in
// kBuiltinNotebook, main.cpp, want); an explicit index argument is a
// 0-based cell index, nil/-1 meaning "the cell under the cursor".

namespace {
NotebookCellType NotebookTypeFromString(const char *s) {
    std::string t = s ? s : "code";
    if (t == "markdown" || t == "md") return NotebookCellType::Markdown;
    if (t == "raw") return NotebookCellType::Raw;
    return NotebookCellType::Code;
}
int NotebookIndexArg(lua_State *L, int idx) {
    return lua_isnoneornil(L, idx) ? -1 : static_cast<int>(luaL_checkinteger(L, idx));
}
}  // namespace

/**
 * @brief Implements mep.notebook_is_buffer(buffer_id?): whether a buffer (default: the current one) is an open .ipynb notebook.
 * @param L Lua state; optional arg 1 is a buffer id.
 * @return Number of values pushed (1: boolean).
 */
int l_notebook_is_buffer(lua_State *L) {
    Editor *ed = GetEditor(L);
    int id = lua_isnoneornil(L, 1) ? ed->CurrentBufferId() : static_cast<int>(luaL_checkinteger(L, 1));
    lua_pushboolean(L, ed->IsNotebookBuffer(id));
    return 1;
}

/**
 * @brief Implements mep.notebook_run_cell(index?): queues a code cell (default: the one under the cursor) on the kernel.
 * @param L Lua state; optional arg 1 is a 0-based cell index.
 * @return Number of values pushed (1: true if the cell was queued).
 */
int l_notebook_run_cell(lua_State *L) {
    Editor *ed = GetEditor(L);
    lua_pushboolean(L, ed->NotebookRunCell(ed->CurrentBufferId(), NotebookIndexArg(L, 1)));
    return 1;
}

/** @brief Implements mep.notebook_run_all(): queues every code cell of the current notebook in order. */
int l_notebook_run_all(lua_State *L) {
    Editor *ed = GetEditor(L);
    ed->NotebookRunAll(ed->CurrentBufferId());
    return 0;
}

/** @brief Implements mep.notebook_run_and_advance(): runs the cell under the cursor and moves to the next (Shift+Enter). */
int l_notebook_run_and_advance(lua_State *L) {
    GetEditor(L)->NotebookRunCellAtCursor(/*advance=*/true, /*insert_below=*/false);
    return 0;
}

/** @brief Implements mep.notebook_run_and_insert(): runs the cell under the cursor and inserts a new one below (Alt+Enter). */
int l_notebook_run_and_insert(lua_State *L) {
    GetEditor(L)->NotebookRunCellAtCursor(/*advance=*/false, /*insert_below=*/true);
    return 0;
}

/** @brief Implements mep.notebook_interrupt(): sends KeyboardInterrupt to the running cell and drops the queue. */
int l_notebook_interrupt(lua_State *L) {
    Editor *ed = GetEditor(L);
    ed->NotebookInterrupt(ed->CurrentBufferId());
    return 0;
}

/** @brief Implements mep.notebook_restart_kernel(): kills and relaunches the current notebook's kernel. */
int l_notebook_restart_kernel(lua_State *L) {
    Editor *ed = GetEditor(L);
    ed->NotebookRestartKernel(ed->CurrentBufferId());
    return 0;
}

/**
 * @brief Implements mep.notebook_clear_outputs(index?): clears one cell's outputs (default: the cursor's cell); pass -1 for every cell.
 * @param L Lua state; optional arg 1 is a 0-based cell index or -1.
 * @return Number of values pushed (0).
 */
int l_notebook_clear_outputs(lua_State *L) {
    Editor *ed = GetEditor(L);
    int idx = lua_isnoneornil(L, 1) ? ed->NotebookCellAtCursor() : static_cast<int>(luaL_checkinteger(L, 1));
    if (lua_isnoneornil(L, 1) && idx < 0) return 0;
    ed->NotebookClearOutputs(ed->CurrentBufferId(), idx);
    return 0;
}

/**
 * @brief Implements mep.notebook_insert_cell(below, type?): inserts an empty cell above/below the cursor's cell and moves into it.
 * @param L Lua state; arg 1 is a boolean (true = below), optional arg 2 is "code"/"markdown"/"raw".
 * @return Number of values pushed (1: the new cell's 0-based index, or -1).
 */
int l_notebook_insert_cell(lua_State *L) {
    bool below = lua_toboolean(L, 1) != 0;
    NotebookCellType type = NotebookTypeFromString(luaL_optstring(L, 2, "code"));
    lua_pushinteger(L, GetEditor(L)->NotebookInsertCell(-1, below, type));
    return 1;
}

/** @brief Implements mep.notebook_delete_cell(index?): deletes a cell (default: the cursor's). */
int l_notebook_delete_cell(lua_State *L) {
    GetEditor(L)->NotebookDeleteCell(NotebookIndexArg(L, 1));
    return 0;
}

/**
 * @brief Implements mep.notebook_set_cell_type(type, index?): changes a cell's type ("code"/"markdown"/"raw").
 * @param L Lua state; arg 1 is the type name, optional arg 2 a 0-based cell index.
 * @return Number of values pushed (0).
 */
int l_notebook_set_cell_type(lua_State *L) {
    NotebookCellType type = NotebookTypeFromString(luaL_checkstring(L, 1));
    GetEditor(L)->NotebookSetCellType(NotebookIndexArg(L, 2), type);
    return 0;
}

/**
 * @brief Implements mep.notebook_move_cell(delta): swaps the cursor's cell with its neighbor (-1 up, +1 down).
 * @param L Lua state; arg 1 is the delta.
 * @return Number of values pushed (0).
 */
int l_notebook_move_cell(lua_State *L) {
    GetEditor(L)->NotebookMoveCell(-1, static_cast<int>(luaL_checkinteger(L, 1)));
    return 0;
}

/**
 * @brief Implements mep.notebook_cell_index(): the 0-based index of the cell under the cursor, or -1.
 * @param L Lua state.
 * @return Number of values pushed (1: integer).
 */
int l_notebook_cell_index(lua_State *L) {
    lua_pushinteger(L, GetEditor(L)->NotebookCellAtCursor());
    return 1;
}

/**
 * @brief Implements mep.notebook_cell_count(): how many cells the current notebook buffer's text has.
 * @param L Lua state.
 * @return Number of values pushed (1: integer, 0 for a non-notebook buffer).
 */
int l_notebook_cell_count(lua_State *L) {
    Editor *ed = GetEditor(L);
    const NotebookSession *sess = ed->NotebookRefresh(ed->CurrentBufferId());
    lua_pushinteger(L, sess ? static_cast<lua_Integer>(sess->spans.size()) : 0);
    return 1;
}

/**
 * @brief Implements mep.notebook_format(): "ipynb" or "rmd" for the current notebook buffer, nil otherwise.
 * @param L Lua state.
 * @return Number of values pushed (1).
 */
int l_notebook_format(lua_State *L) {
    Editor *ed = GetEditor(L);
    const NotebookSession *sess = ed->GetNotebook(ed->CurrentBufferId());
    if (!sess) {
        lua_pushnil(L);
        return 1;
    }
    lua_pushstring(L, sess->format == NotebookFormat::Rmd ? "rmd" : "ipynb");
    return 1;
}

/**
 * @brief Implements mep.notebook_cell_type(index): "code", "markdown" or "raw" for a cell of the current notebook.
 * @param L Lua state; arg 1 is a 0-based cell index.
 * @return Number of values pushed (1: the type, or nil when out of range / not a notebook).
 */
int l_notebook_cell_type(lua_State *L) {
    Editor *ed = GetEditor(L);
    const NotebookSession *sess = ed->NotebookRefresh(ed->CurrentBufferId());
    const lua_Integer i = luaL_checkinteger(L, 1);
    if (!sess || i < 0 || i >= static_cast<lua_Integer>(sess->spans.size())) {
        lua_pushnil(L);
        return 1;
    }
    const NotebookCellType t = sess->spans[static_cast<size_t>(i)].type;
    lua_pushstring(L, t == NotebookCellType::Code ? "code" : t == NotebookCellType::Markdown ? "markdown" : "raw");
    return 1;
}

/**
 * @brief Implements mep.notebook_goto_cell(index): moves the cursor to a cell's first body row (index clamped).
 * @param L Lua state; arg 1 is a 0-based cell index.
 * @return Number of values pushed (1: true if the cursor moved).
 */
int l_notebook_goto_cell(lua_State *L) {
    lua_pushboolean(L, GetEditor(L)->NotebookGotoCell(static_cast<int>(luaL_checkinteger(L, 1))));
    return 1;
}

/**
 * @brief Implements mep.notebook_set_python(command): sets the interpreter notebook kernels launch with (default "python3").
 * @param L Lua state; arg 1 is the executable name or path.
 * @return Number of values pushed (0).
 */
int l_notebook_set_python(lua_State *L) {
    GetEditor(L)->SetNotebookPython(luaL_checkstring(L, 1));
    return 0;
}

/**
 * @brief Implements mep.notebook_set_fig_path(prefix): where .Rmd chunk plots are exported (knitr's fig.path; "" = off).
 * @param L Lua state; arg 1 the prefix, relative to the document (default "figures/").
 * @return Number of values pushed (0).
 */
int l_notebook_set_fig_path(lua_State *L) {
    GetEditor(L)->SetNotebookFigPath(luaL_checkstring(L, 1));
    return 0;
}

/**
 * @brief Implements mep.notebook_open_figure(cell, output): opens a plot output in the image viewer, as clicking it does.
 * @param L Lua state; arg 1 the 0-based cell index, arg 2 the 0-based output index (current buffer).
 * @return Number of values pushed (0).
 */
int l_notebook_open_figure(lua_State *L) {
    Editor *ed = GetEditor(L);
    ed->NotebookOpenFigure(ed->CurrentBufferId(), static_cast<int>(luaL_checkinteger(L, 1)),
                           static_cast<int>(luaL_checkinteger(L, 2)));
    return 0;
}

/**
 * @brief Implements mep.notebook_figure_path(cell, output): the file a plot output is exported to, or nil.
 * @param L Lua state; arg 1 the 0-based cell index, arg 2 the 0-based output index (current buffer).
 * @return Number of values pushed (1).
 */
int l_notebook_figure_path(lua_State *L) {
    Editor *ed = GetEditor(L);
    std::string p = ed->NotebookFigurePath(ed->CurrentBufferId(), static_cast<int>(luaL_checkinteger(L, 1)),
                                           static_cast<int>(luaL_checkinteger(L, 2)));
    if (p.empty()) lua_pushnil(L); else lua_pushstring(L, p.c_str());
    return 1;
}

namespace {
// Reads a kernel "mode" string into the enum (default Script -- the
// safest for an unknown value, since a stateless run can't corrupt a
// long-lived process's namespace).
NotebookKernelSpec::Mode NotebookModeFromString(const char *s) {
    std::string m = s ? s : "";
    if (m == "python") return NotebookKernelSpec::Mode::Python;
    if (m == "protocol") return NotebookKernelSpec::Mode::Protocol;
    if (m == "r") return NotebookKernelSpec::Mode::R;
    return NotebookKernelSpec::Mode::Script;
}
}  // namespace

/**
 * @brief Implements mep.notebook_set_kernels(list): replaces the code-cell kernel registry.
 * @param L Lua state; arg 1 is an array of {name=, display_name=, language=, command=<array>, mode=} tables.
 * @return Number of values pushed (0).
 */
int l_notebook_set_kernels(lua_State *L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    std::vector<NotebookKernelSpec> specs;
    lua_Integer n = luaL_len(L, 1);
    for (lua_Integer i = 1; i <= n; i++) {
        lua_rawgeti(L, 1, i);
        if (lua_istable(L, -1)) {
            NotebookKernelSpec spec;
            lua_getfield(L, -1, "name");
            spec.name = lua_isstring(L, -1) ? lua_tostring(L, -1) : "";
            lua_pop(L, 1);
            lua_getfield(L, -1, "display_name");
            spec.display_name = lua_isstring(L, -1) ? lua_tostring(L, -1) : "";
            lua_pop(L, 1);
            lua_getfield(L, -1, "language");
            spec.language = lua_isstring(L, -1) ? lua_tostring(L, -1) : "";
            lua_pop(L, 1);
            lua_getfield(L, -1, "mode");
            spec.mode = NotebookModeFromString(lua_isstring(L, -1) ? lua_tostring(L, -1) : nullptr);
            lua_pop(L, 1);
            lua_getfield(L, -1, "command");
            if (lua_istable(L, -1)) {
                lua_Integer cn = luaL_len(L, -1);
                for (lua_Integer c = 1; c <= cn; c++) {
                    lua_rawgeti(L, -1, c);
                    if (lua_isstring(L, -1)) spec.command.emplace_back(lua_tostring(L, -1));
                    lua_pop(L, 1);
                }
            } else if (lua_isstring(L, -1)) {
                spec.command.emplace_back(lua_tostring(L, -1));
            }
            lua_pop(L, 1);
            specs.push_back(std::move(spec));
        }
        lua_pop(L, 1);
    }
    GetEditor(L)->SetNotebookKernels(std::move(specs));
    return 0;
}

/**
 * @brief Implements mep.notebook_kernels(): array of {name=, display_name=, language=} for every registered kernel.
 * @param L Lua state.
 * @return Number of values pushed (1).
 */
int l_notebook_kernels(lua_State *L) {
    const std::vector<NotebookKernelSpec> &specs = GetEditor(L)->NotebookKernels();
    lua_createtable(L, static_cast<int>(specs.size()), 0);
    for (size_t i = 0; i < specs.size(); i++) {
        lua_newtable(L);
        lua_pushstring(L, specs[i].name.c_str());
        lua_setfield(L, -2, "name");
        lua_pushstring(L, specs[i].display_name.c_str());
        lua_setfield(L, -2, "display_name");
        lua_pushstring(L, specs[i].language.c_str());
        lua_setfield(L, -2, "language");
        lua_rawseti(L, -2, static_cast<int>(i + 1));
    }
    return 1;
}

/**
 * @brief Implements mep.notebook_cell_kernel(index?): the kernel name a cell effectively runs on (its own or the default).
 * @param L Lua state; optional arg 1 is a 0-based cell index (default: the cursor's cell).
 * @return Number of values pushed (1: string, or nil outside a notebook).
 */
int l_notebook_cell_kernel(lua_State *L) {
    Editor *ed = GetEditor(L);
    std::string name = ed->NotebookCellKernelName(ed->CurrentBufferId(), NotebookIndexArg(L, 1));
    if (name.empty() && !ed->IsNotebookBuffer(ed->CurrentBufferId())) {
        lua_pushnil(L);
    } else {
        lua_pushstring(L, name.c_str());
    }
    return 1;
}

/**
 * @brief Implements mep.notebook_set_cell_kernel(name, index?): sets which kernel a cell runs on.
 * @param L Lua state; arg 1 is the kernel name (or "" to follow the notebook default), optional arg 2 a 0-based cell index.
 * @return Number of values pushed (1: true on success).
 */
int l_notebook_set_cell_kernel(lua_State *L) {
    Editor *ed = GetEditor(L);
    const char *name = luaL_optstring(L, 1, "");
    lua_pushboolean(L, ed->NotebookSetCellKernel(ed->CurrentBufferId(), NotebookIndexArg(L, 2), name));
    return 1;
}

/**
 * @brief Implements mep.notebook_default_kernel(): the kernel name cells run on when they pick none.
 * @param L Lua state.
 * @return Number of values pushed (1: string, or nil outside a notebook).
 */
int l_notebook_default_kernel(lua_State *L) {
    Editor *ed = GetEditor(L);
    std::string name = ed->NotebookDefaultKernelName(ed->CurrentBufferId());
    if (name.empty()) lua_pushnil(L);
    else lua_pushstring(L, name.c_str());
    return 1;
}

/**
 * @brief Implements mep.notebook_cell_language(row): the treesitter filetype for the cell containing a 1-based buffer row.
 * @param L Lua state; arg 1 is a 1-based buffer row.
 * @return Number of values pushed (1: string like "py"/"r"/"md", or nil for none).
 */
int l_notebook_cell_language(lua_State *L) {
    Editor *ed = GetEditor(L);
    int row = static_cast<int>(luaL_checkinteger(L, 1)) - 1;   // Lua rows are 1-based
    std::string lang = ed->NotebookCellLanguageAtRow(ed->CurrentBufferId(), row);
    if (lang.empty()) lua_pushnil(L);
    else lua_pushstring(L, lang.c_str());
    return 1;
}

// Returns the current code cell's source bounds and its selected kernel
// language. Bounds are 1-based and end-exclusive, matching replace_lines.
int l_notebook_lsp_context(lua_State *L) {
    Editor *ed = GetEditor(L);
    int row = static_cast<int>(luaL_checkinteger(L, 1)) - 1;
    int first = 0, end = 0;
    std::string language;
    if (!ed->NotebookCellLspContext(ed->CurrentBufferId(), row, &first, &end, &language)) {
        lua_pushnil(L);
        return 1;
    }
    lua_newtable(L);
    lua_pushinteger(L, first + 1); lua_setfield(L, -2, "first_row");
    lua_pushinteger(L, end + 1); lua_setfield(L, -2, "end_row");
    lua_pushstring(L, language.c_str()); lua_setfield(L, -2, "language");
    return 1;
}

/**
 * @brief Implements mep.notebook_status(): {status=, python=, cells=, running=, queued=} for the current notebook, or nil.
 * @param L Lua state.
 * @return Number of values pushed (1).
 */
int l_notebook_status(lua_State *L) {
    Editor *ed = GetEditor(L);
    const NotebookSession *sess = ed->NotebookRefresh(ed->CurrentBufferId());
    if (!sess) {
        lua_pushnil(L);
        return 1;
    }
    // The reported status/python/error describe the notebook's default
    // kernel (what a cell runs on unless it picks another); `running`/
    // `queued` are notebook-wide since runs are sequential across kernels.
    std::string default_kernel = ed->NotebookDefaultKernelName(ed->CurrentBufferId());
    const NotebookSession::KernelProc *kp = ed->NotebookKernelState(ed->CurrentBufferId(), default_kernel);
    lua_newtable(L);
    lua_pushstring(L, kp ? kp->status.c_str() : "not started");
    lua_setfield(L, -2, "status");
    lua_pushstring(L, kp ? kp->version.c_str() : "");
    lua_setfield(L, -2, "python");
    lua_pushstring(L, default_kernel.c_str());
    lua_setfield(L, -2, "kernel");
    lua_pushinteger(L, static_cast<lua_Integer>(sess->doc.cells.size()));
    lua_setfield(L, -2, "cells");
    lua_pushboolean(L, sess->running_uid != 0);
    lua_setfield(L, -2, "running");
    lua_pushinteger(L, static_cast<lua_Integer>(sess->run_queue.size()));
    lua_setfield(L, -2, "queued");
    lua_pushstring(L, kp ? kp->last_error.c_str() : "");
    lua_setfield(L, -2, "error");
    return 1;
}

/**
 * @brief Whether `mep.opt.search_system_rg` asks for the system ripgrep over the builtin searcher.
 * @param L Lua state (stack left unchanged).
 */
bool SearchPrefersSystemRg(lua_State *L) {
    bool prefer = false;
    lua_getglobal(L, "mep");
    if (lua_istable(L, -1)) {
        lua_getfield(L, -1, "opt");
        if (lua_istable(L, -1)) {
            lua_getfield(L, -1, "search_system_rg");
            prefer = lua_toboolean(L, -1) != 0;
            lua_pop(L, 1);
        }
        lua_pop(L, 1);
    }
    lua_pop(L, 1);
    return prefer;
}

/**
 * @brief Implements mep.defer(seconds, fn): calls fn once, on the main thread, after `seconds` -- without blocking
 *        the editor (an in-process job that waits; mep.job_kill(id) cancels it before fn runs).
 * @param L Lua state; arg 1 is the delay in seconds, arg 2 the function.
 * @return Number of values pushed (1: the job id).
 */
int l_defer(lua_State *L) {
    const double seconds = std::max(0.0, luaL_checknumber(L, 1));
    luaL_checktype(L, 2, LUA_TFUNCTION);
    LuaEnv *env = GetLuaEnv(L);
    lua_pushvalue(L, 2);
    const int fn_ref = luaL_ref(L, LUA_REGISTRYINDEX);
    Job::Task task = [seconds](const Job::EmitLine &, const std::atomic<bool> &cancelled) {
        const auto until = std::chrono::steady_clock::now() + std::chrono::duration<double>(seconds);
        while (!cancelled.load() && std::chrono::steady_clock::now() < until)
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        return cancelled.load() ? 1 : 0;
    };
    JobManager::Callbacks cb;
    cb.on_exit = [env, fn_ref](int code) {
        if (code == 0) env->CallRef(fn_ref);
        env->UnrefFunction(fn_ref);
    };
    lua_pushinteger(L, JobManager::Instance().SpawnTask(std::move(task), std::move(cb), "defer"));
    return 1;
}

/**
 * @brief Implements mep.notebook_cell_outputs(index): array of {kind=, name=, text=, has_image=, execution_count=} for a cell's
 * outputs (cell_type/execution_count/source on the table too), or nil -- what tests/agents use to read results back.
 * @param L Lua state; arg 1 is a 0-based cell index.
 * @return Number of values pushed (1).
 */
int l_notebook_cell_outputs(lua_State *L) {
    Editor *ed = GetEditor(L);
    const NotebookSession *sess = ed->NotebookRefresh(ed->CurrentBufferId());
    int idx = static_cast<int>(luaL_checkinteger(L, 1));
    if (!sess || idx < 0 || idx >= static_cast<int>(sess->doc.cells.size())) {
        lua_pushnil(L);
        return 1;
    }
    const NotebookCell &cell = sess->doc.cells[static_cast<size_t>(idx)];
    lua_newtable(L);
    lua_pushstring(L, cell.type == NotebookCellType::Code ? "code" : cell.type == NotebookCellType::Markdown ? "markdown" : "raw");
    lua_setfield(L, -2, "cell_type");
    lua_pushinteger(L, cell.execution_count);
    lua_setfield(L, -2, "execution_count");
    lua_pushstring(L, cell.source.c_str());
    lua_setfield(L, -2, "source");
    lua_pushstring(L, cell.run_state == NotebookCell::RunState::Idle      ? "idle"
                      : cell.run_state == NotebookCell::RunState::Queued ? "queued"
                                                                          : "running");
    lua_setfield(L, -2, "run_state");
    lua_newtable(L);
    int n = 0;
    for (const NotebookOutput &o : cell.outputs) {
        lua_newtable(L);
        const char *kind = o.kind == NotebookOutput::Kind::Stream          ? "stream"
                           : o.kind == NotebookOutput::Kind::ExecuteResult ? "execute_result"
                           : o.kind == NotebookOutput::Kind::DisplayData   ? "display_data"
                                                                           : "error";
        lua_pushstring(L, kind);
        lua_setfield(L, -2, "kind");
        lua_pushstring(L, o.name.c_str());
        lua_setfield(L, -2, "name");
        lua_pushstring(L, o.text.c_str());
        lua_setfield(L, -2, "text");
        lua_pushboolean(L, !o.image_png.empty());
        lua_setfield(L, -2, "has_image");
        lua_pushinteger(L, o.execution_count);
        lua_setfield(L, -2, "execution_count");
        lua_pushstring(L, o.ename.c_str());
        lua_setfield(L, -2, "ename");
        lua_rawseti(L, -2, ++n);
    }
    lua_setfield(L, -2, "outputs");
    return 1;
}

int l_job_start(lua_State *L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    std::vector<std::string> argv;
    lua_Integer n = static_cast<lua_Integer>(lua_rawlen(L, 1));
    for (lua_Integer i = 1; i <= n; i++) {
        lua_rawgeti(L, 1, i);
        argv.emplace_back(luaL_checkstring(L, -1));
        lua_pop(L, 1);
    }

    std::string cwd;
    std::vector<std::pair<std::string, std::string>> extra_env;
    int on_stdout_ref = LUA_NOREF, on_stderr_ref = LUA_NOREF, on_exit_ref = LUA_NOREF;
    if (lua_gettop(L) >= 2 && lua_istable(L, 2)) {
        lua_getfield(L, 2, "cwd");
        if (lua_isstring(L, -1)) cwd = lua_tostring(L, -1);
        lua_pop(L, 1);
        // env = {NAME = value, ...}: set in the child's environment only.
        lua_getfield(L, 2, "env");
        if (lua_istable(L, -1)) {
            lua_pushnil(L);
            while (lua_next(L, -2) != 0) {
                if (lua_type(L, -2) == LUA_TSTRING && lua_isstring(L, -1))
                    extra_env.emplace_back(lua_tostring(L, -2), lua_tostring(L, -1));
                lua_pop(L, 1);
            }
        }
        lua_pop(L, 1);
        on_stdout_ref = RefField(L, 2, "on_stdout");
        on_stderr_ref = RefField(L, 2, "on_stderr");
        on_exit_ref = RefField(L, 2, "on_exit");
    }

    // WORKSPACES_PLAN.md decision 4 / "Risks": the safe default is the
    // active workspace root, not the process cwd -- an async job started
    // just before a workspace switch then still runs where it was asked.
    if (cwd.empty()) cwd = GetEditor(L)->ActiveRoot();

    LuaEnv *env = GetLuaEnv(L);
    JobManager::Callbacks cb;
    if (on_stdout_ref != LUA_NOREF) {
        /**
         * @brief Forwards a line of the job's stdout to the registered Lua on_stdout callback.
         * @param line One line of stdout output.
         */
        cb.on_stdout = [env, on_stdout_ref](const std::string &line) { env->CallRefWithString(on_stdout_ref, line); };
    }
    if (on_stderr_ref != LUA_NOREF) {
        /**
         * @brief Forwards a line of the job's stderr to the registered Lua on_stderr callback.
         * @param line One line of stderr output.
         */
        cb.on_stderr = [env, on_stderr_ref](const std::string &line) { env->CallRefWithString(on_stderr_ref, line); };
    }
    /**
     * @brief Invokes the registered Lua on_exit callback with the job's exit code, then releases all three callback refs.
     * @param code Process exit code (-1 if killed or never started).
     */
    cb.on_exit = [env, on_stdout_ref, on_stderr_ref, on_exit_ref](int code) {
        if (on_exit_ref != LUA_NOREF) env->CallRefWithInt(on_exit_ref, code);
        if (on_stdout_ref != LUA_NOREF) env->UnrefFunction(on_stdout_ref);
        if (on_stderr_ref != LUA_NOREF) env->UnrefFunction(on_stderr_ref);
        if (on_exit_ref != LUA_NOREF) env->UnrefFunction(on_exit_ref);
    };

    // git: the in-house implementation (src/git/, DEPENDENCY_REMOVAL_PLAN.md
    // Phase 4) for every command it covers, as an in-process task with the
    // same line/exit-code shape the CLI job had. Network commands (push,
    // pull, fetch...) and anything outside the subset still run the CLI.
    // (A caller passing its own env -- GIT_DIR, GIT_INDEX_FILE, ... -- gets
    // the CLI, which is the one that honours it.)
    if (!argv.empty() && argv[0] == "git" && extra_env.empty()) {
        if (int id = mep::git::SpawnInHouse(argv, cwd, cb)) {
            lua_pushinteger(L, id);
            return 1;
        }
    }

    // ripgrep argvs run on the builtin searcher (project_search.h) for any
    // rg argv it understands, so every project search written against rg
    // -- mep's own live grep/find files/todo scan, and a user's -- works
    // with nothing installed (plans/DEPENDENCY_REMOVAL_PLAN.md). The real
    // rg only runs when `mep.opt.search_system_rg` is set and it is on
    // PATH, or for flags the builtin does not support.
    if (!argv.empty() && argv[0] == "rg" && !(SearchPrefersSystemRg(L) && mep::compat::ProgramOnPath("rg"))) {
        if (std::optional<mep_search::Options> opts = mep_search::ParseRgArgs(argv)) {
            Job::Task task = [opts = std::move(*opts), cwd](const Job::EmitLine &emit,
                                                            const std::atomic<bool> &cancelled) {
                return mep_search::Run(opts, cwd, emit, cancelled);
            };
            lua_pushinteger(L, JobManager::Instance().SpawnTask(std::move(task), std::move(cb), "rg (builtin)"));
            return 1;
        }
    }

    int id = JobManager::Instance().Spawn(argv, cwd, std::move(cb), /*use_pty=*/false, std::move(extra_env));
    lua_pushinteger(L, id);
    return 1;
}

// mep.audio_record_start{dir=, prefix=, chunk_seconds=, sample_rate=,
//                        on_chunk=fn(path), on_warn=fn(msg),
//                        on_error=fn(msg), on_exit=fn(code)} -> id
// In-house microphone recording (audio_capture.h): 16-bit mono WAV
// segments of chunk_seconds each (default 4) at sample_rate (default
// 16000), written as <dir>/<prefix>_000.wav, _001.wav, ... -- each handed
// to on_chunk once complete. Runs as an in-process job, so `id` is a job
// id: mep.audio_record_stop(id) (= mep.job_kill) ends it, after which the
// final partial segment still arrives through on_chunk and on_exit(0)
// follows. A failure (no device, microphone access refused, write error)
// calls on_error(msg) and then on_exit with a non-zero code.
/**
 * @brief Implements mep.audio_record_start(opts): starts in-house microphone recording into WAV segments.
 * @param L Lua state; arg 1 is the options table.
 * @return Number of values pushed (1: the recording's job id).
 */
int l_audio_record_start(lua_State *L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    mep::audio::SegmentOptions opts;
    lua_getfield(L, 1, "dir");
    if (lua_isstring(L, -1)) opts.dir = lua_tostring(L, -1);
    lua_pop(L, 1);
    lua_getfield(L, 1, "prefix");
    if (lua_isstring(L, -1)) opts.prefix = lua_tostring(L, -1);
    lua_pop(L, 1);
    lua_getfield(L, 1, "chunk_seconds");
    if (lua_isnumber(L, -1)) opts.chunk_seconds = static_cast<double>(lua_tonumber(L, -1));
    lua_pop(L, 1);
    lua_getfield(L, 1, "sample_rate");
    if (lua_isnumber(L, -1)) opts.out_rate = static_cast<int>(lua_tointeger(L, -1));
    lua_pop(L, 1);
    if (opts.dir.empty()) return luaL_error(L, "mep.audio_record_start: `dir` is required");
    if (opts.chunk_seconds < 0.5) opts.chunk_seconds = 0.5;
    if (opts.out_rate < 8000 || opts.out_rate > 192000) opts.out_rate = 16000;
    const int on_chunk_ref = RefField(L, 1, "on_chunk");
    const int on_warn_ref = RefField(L, 1, "on_warn");
    const int on_error_ref = RefField(L, 1, "on_error");
    const int on_exit_ref = RefField(L, 1, "on_exit");

    // The task speaks the job's line protocol: "chunk\t<path>",
    // "warn\t<msg>", "error\t<msg>", one event per line.
    Job::Task task = [opts](const Job::EmitLine &emit, const std::atomic<bool> &cancelled) {
        /**
         * @brief Emits one tagged event line and wakes the main loop so it is delivered promptly.
         */
        auto send = [&emit](const char *tag, std::string text) {
            for (char &c : text)
                if (c == '\n' || c == '\r') c = ' ';
            emit(std::string(tag) + "\t" + text);
            mep::WakeMainLoop();
        };
        mep::audio::RecordEvents events;
        events.on_segment = [&send](const std::string &path) { send("chunk", path); };
        events.on_warning = [&send](const std::string &msg) { send("warn", msg); };
        std::string error;
        const int rc = mep::audio::RecordSegments(opts, events, cancelled, &error);
        if (rc != 0) send("error", error.empty() ? std::string("audio capture failed") : error);
        return rc;
    };
    LuaEnv *env = GetLuaEnv(L);
    JobManager::Callbacks cb;
    /**
     * @brief Dispatches one tagged event line to the matching Lua callback.
     * @param line "<tag>\t<payload>".
     */
    // A stopped recording is a killed job (JobManager reports -1), so the
    // exit code Lua sees comes from whether an "error" line arrived.
    auto failed = std::make_shared<bool>(false);
    cb.on_stdout = [env, on_chunk_ref, on_warn_ref, on_error_ref, failed](const std::string &line) {
        const size_t tab = line.find('\t');
        if (tab == std::string::npos) return;
        const std::string tag = line.substr(0, tab), payload = line.substr(tab + 1);
        if (tag == "error") *failed = true;
        const int ref = tag == "chunk"   ? on_chunk_ref
                        : tag == "warn"  ? on_warn_ref
                        : tag == "error" ? on_error_ref
                                         : LUA_NOREF;
        if (ref != LUA_NOREF) env->CallRefWithString(ref, payload);
    };
    /**
     * @brief Calls on_exit with the recording's exit code, then releases every callback ref.
     * @param code The job's exit code (-1 once stopped); Lua gets 0 unless an error was reported.
     */
    cb.on_exit = [env, on_chunk_ref, on_warn_ref, on_error_ref, on_exit_ref, failed](int code) {
        if (on_exit_ref != LUA_NOREF) env->CallRefWithInt(on_exit_ref, *failed ? (code > 0 ? code : 1) : 0);
        for (int ref : {on_chunk_ref, on_warn_ref, on_error_ref, on_exit_ref})
            if (ref != LUA_NOREF) env->UnrefFunction(ref);
    };
    lua_pushinteger(L, JobManager::Instance().SpawnTask(std::move(task), std::move(cb), "audio capture"));
    return 1;
}

// --- mep.git: the in-house git (src/git/) ---------------------------------

namespace {
std::vector<std::string> GitArgvFromTable(lua_State *L, int idx) {
    std::vector<std::string> argv;
    lua_Integer n = static_cast<lua_Integer>(lua_rawlen(L, idx));
    for (lua_Integer i = 1; i <= n; i++) {
        lua_rawgeti(L, idx, i);
        argv.emplace_back(luaL_checkstring(L, -1));
        lua_pop(L, 1);
    }
    if (argv.empty() || argv[0] != "git") argv.insert(argv.begin(), "git");
    return argv;
}
void PushStringList(lua_State *L, const std::vector<std::string> &v) {
    lua_createtable(L, static_cast<int>(v.size()), 0);
    for (size_t i = 0; i < v.size(); i++) {
        lua_pushlstring(L, v[i].data(), v[i].size());
        lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
    }
}
std::string GitDirArg(lua_State *L, int idx) {
    if (lua_isstring(L, idx)) return lua_tostring(L, idx);
    return GetEditor(L)->ActiveRoot();
}
}  // namespace

/**
 * @brief Implements mep.git.run(argv, opts, cb): runs a git command (argv with or without the leading 'git') on a
 * worker thread -- in-house when supported, else the git CLI -- and calls cb(code, out_lines, err_lines).
 * opts.cwd defaults to the active workspace root.
 * @param L Lua state.
 * @return Number of values pushed (1: the job id).
 */
int l_git_run(lua_State *L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    std::vector<std::string> argv = GitArgvFromTable(L, 1);
    std::string cwd;
    if (lua_istable(L, 2)) {
        lua_getfield(L, 2, "cwd");
        if (lua_isstring(L, -1)) cwd = lua_tostring(L, -1);
        lua_pop(L, 1);
    }
    if (cwd.empty()) cwd = GetEditor(L)->ActiveRoot();
    int cb_ref = LUA_NOREF;
    if (lua_isfunction(L, 3)) {
        lua_pushvalue(L, 3);
        cb_ref = luaL_ref(L, LUA_REGISTRYINDEX);
    }
    LuaEnv *env = GetLuaEnv(L);
    Editor *ed = GetEditor(L);
    auto out = std::make_shared<std::vector<std::string>>();
    auto err = std::make_shared<std::vector<std::string>>();
    JobManager::Callbacks cb;
    cb.on_stdout = [out](const std::string &line) { out->push_back(line); };
    cb.on_stderr = [err](const std::string &line) { err->push_back(line); };
    cb.on_exit = [env, ed, cb_ref, out, err](int code) {
        if (cb_ref == LUA_NOREF) return;
        lua_State *S = env->State();
        lua_rawgeti(S, LUA_REGISTRYINDEX, cb_ref);
        lua_pushinteger(S, code);
        PushStringList(S, *out);
        PushStringList(S, *err);
        if (lua_pcall(S, 3, 0, 0) != LUA_OK) {
            const char *msg = lua_tostring(S, -1);
            if (ed) ed->SetStatusMessage(std::string("Lua error: ") + (msg ? msg : "?"));
            lua_pop(S, 1);
        }
        luaL_unref(S, LUA_REGISTRYINDEX, cb_ref);
    };
    lua_pushinteger(L, mep::git::SpawnGit(argv, cwd, std::move(cb)));
    return 1;
}

/**
 * @brief Implements mep.git.supported(argv): whether the in-house git handles this command (no CLI needed).
 * @param L Lua state.
 * @return Number of values pushed (1).
 */
int l_git_supported(lua_State *L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    lua_pushboolean(L, mep::git::InHouseEnabled() && mep::git::IsSupported(GitArgvFromTable(L, 1)));
    return 1;
}

/**
 * @brief Implements mep.git.use_cli([bool]): with an argument, routes every git command to the CLI (true) or back to
 * the in-house implementation (false); returns whether the CLI is in use.
 * @param L Lua state.
 * @return Number of values pushed (1).
 */
int l_git_use_cli(lua_State *L) {
    if (lua_isboolean(L, 1)) mep::git::SetUseCli(lua_toboolean(L, 1) != 0);
    lua_pushboolean(L, !mep::git::InHouseEnabled());
    return 1;
}

/**
 * @brief Implements mep.audio_record_stop(id): ends an mep.audio_record_start recording (its final segment and on_exit still follow).
 * @param L Lua state; arg 1 is the recording's id.
 * @return Number of values pushed (0).
 */
int l_audio_record_stop(lua_State *L) {
    JobManager::Instance().Kill(static_cast<int>(luaL_checkinteger(L, 1)));
    return 0;
}

/**
 * @brief Implements mep.git.toplevel([dir]): the worktree root containing dir, or nil.
 * @param L Lua state.
 * @return Number of values pushed (1).
 */
int l_git_toplevel(lua_State *L) {
    std::unique_ptr<mep::git::Repo> repo = mep::git::Repo::Discover(GitDirArg(L, 1), nullptr);
    if (!repo || repo->IsBare()) {
        lua_pushnil(L);
        return 1;
    }
    lua_pushstring(L, repo->WorkTree().c_str());
    return 1;
}

/**
 * @brief Implements mep.git.status([dir], [opts]): a structured `git status` (synchronous -- use mep.git.run for
 * big trees): {branch=, detached=, unborn=, head=, upstream=, ahead=, behind=, gone=, changes={{x=,y=,path=,orig=}},
 * untracked={...}, ignored={...}}; nil, err when dir is not in a repository. opts.ignored / opts.untracked ('no',
 * 'normal', 'all').
 * @param L Lua state.
 * @return Number of values pushed (1 or 2).
 */
int l_git_status(lua_State *L) {
    std::string err;
    std::unique_ptr<mep::git::Repo> repo = mep::git::Repo::Discover(GitDirArg(L, 1), &err);
    if (!repo) {
        lua_pushnil(L);
        lua_pushstring(L, err.c_str());
        return 2;
    }
    mep::git::StatusOptions so;
    if (lua_istable(L, 2)) {
        lua_getfield(L, 2, "ignored");
        so.ignored = lua_toboolean(L, -1) != 0;
        lua_pop(L, 1);
        lua_getfield(L, 2, "untracked");
        if (lua_isstring(L, -1)) {
            std::string u = lua_tostring(L, -1);
            so.untracked_set = true;
            so.untracked = u == "no" ? mep::git::StatusOptions::Untracked::No
                           : u == "all" ? mep::git::StatusOptions::Untracked::All
                                        : mep::git::StatusOptions::Untracked::Normal;
        }
        lua_pop(L, 1);
    }
    mep::git::StatusResult st;
    if (!mep::git::Status(*repo, so, st, &err)) {
        lua_pushnil(L);
        lua_pushstring(L, err.c_str());
        return 2;
    }
    lua_newtable(L);
    lua_pushstring(L, st.branch.branch.c_str());
    lua_setfield(L, -2, "branch");
    lua_pushboolean(L, st.branch.detached);
    lua_setfield(L, -2, "detached");
    lua_pushboolean(L, st.branch.unborn);
    lua_setfield(L, -2, "unborn");
    lua_pushstring(L, st.branch.head.IsNull() ? "" : st.branch.head.Hex().c_str());
    lua_setfield(L, -2, "head");
    if (st.branch.has_upstream) {
        lua_pushstring(L, st.branch.upstream.c_str());
        lua_setfield(L, -2, "upstream");
        lua_pushinteger(L, st.branch.ahead);
        lua_setfield(L, -2, "ahead");
        lua_pushinteger(L, st.branch.behind);
        lua_setfield(L, -2, "behind");
        lua_pushboolean(L, st.branch.gone);
        lua_setfield(L, -2, "gone");
    }
    lua_pushstring(L, repo->WorkTree().c_str());
    lua_setfield(L, -2, "root");
    lua_createtable(L, static_cast<int>(st.changes.size()), 0);
    for (size_t i = 0; i < st.changes.size(); i++) {
        const mep::git::StatusEntry &e = st.changes[i];
        lua_newtable(L);
        lua_pushlstring(L, &e.x, 1);
        lua_setfield(L, -2, "x");
        lua_pushlstring(L, &e.y, 1);
        lua_setfield(L, -2, "y");
        lua_pushstring(L, e.path.c_str());
        lua_setfield(L, -2, "path");
        if (!e.orig_path.empty()) {
            lua_pushstring(L, e.orig_path.c_str());
            lua_setfield(L, -2, "orig");
        }
        lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
    }
    lua_setfield(L, -2, "changes");
    PushStringList(L, st.untracked);
    lua_setfield(L, -2, "untracked");
    PushStringList(L, st.ignored);
    lua_setfield(L, -2, "ignored");
    return 1;
}

/**
 * @brief Implements mep.git.log([dir], [opts]): recent commits, synchronously -- {{hash=, short=, author=, email=,
 * time=, subject=, parents={...}}}; opts.n (default 100), opts.rev (default HEAD).
 * @param L Lua state.
 * @return Number of values pushed (1 or 2).
 */
int l_git_log(lua_State *L) {
    std::string err;
    std::unique_ptr<mep::git::Repo> repo = mep::git::Repo::Discover(GitDirArg(L, 1), &err);
    if (!repo) {
        lua_pushnil(L);
        lua_pushstring(L, err.c_str());
        return 2;
    }
    long n = 100;
    std::string rev = "HEAD";
    if (lua_istable(L, 2)) {
        lua_getfield(L, 2, "n");
        if (lua_isnumber(L, -1)) n = static_cast<long>(lua_tointeger(L, -1));
        lua_pop(L, 1);
        lua_getfield(L, 2, "rev");
        if (lua_isstring(L, -1)) rev = lua_tostring(L, -1);
        lua_pop(L, 1);
    }
    std::vector<std::string> argv = {"git", "log", "--format=%H%x1f%h%x1f%an%x1f%ae%x1f%ct%x1f%P%x1f%s",
                                     "-n", std::to_string(n), rev};
    std::string out;
    int code = mep::git::RunCommand(argv, repo->WorkTree().empty() ? repo->GitDir() : repo->WorkTree(), out, err);
    if (code != 0) {
        lua_pushnil(L);
        lua_pushstring(L, err.c_str());
        return 2;
    }
    lua_newtable(L);
    size_t pos = 0;
    lua_Integer k = 0;
    while (pos < out.size()) {
        size_t nl = out.find('\n', pos);
        if (nl == std::string::npos) nl = out.size();
        std::string line = out.substr(pos, nl - pos);
        pos = nl + 1;
        std::vector<std::string> f;
        size_t s = 0;
        for (;;) {
            size_t e = line.find('\x1f', s);
            f.push_back(line.substr(s, e == std::string::npos ? std::string::npos : e - s));
            if (e == std::string::npos) break;
            s = e + 1;
        }
        if (f.size() < 7) continue;
        lua_newtable(L);
        const char *keys[] = {"hash", "short", "author", "email", "time", "parents", "subject"};
        for (size_t i = 0; i < 7; i++) {
            if (i == 4) lua_pushinteger(L, std::strtoll(f[i].c_str(), nullptr, 10));
            else if (i == 5) {
                std::vector<std::string> ps;
                size_t q = 0;
                while (q < f[i].size()) {
                    size_t sp = f[i].find(' ', q);
                    if (sp == std::string::npos) sp = f[i].size();
                    ps.push_back(f[i].substr(q, sp - q));
                    q = sp + 1;
                }
                PushStringList(L, ps);
            } else lua_pushstring(L, f[i].c_str());
            lua_setfield(L, -2, keys[i]);
        }
        lua_rawseti(L, -2, ++k);
    }
    return 1;
}

/**
 * @brief Implements mep.job_write(id, text): writes text to a running job's stdin.
 * @param L Lua state; arg 1 is the job id, arg 2 the text to write.
 * @return Number of values pushed (1: true if the write succeeded).
 */
int l_job_write(lua_State *L) {
    int id = static_cast<int>(luaL_checkinteger(L, 1));
    size_t len = 0;
    const char *s = luaL_checklstring(L, 2, &len);
    bool ok = JobManager::Instance().WriteStdin(id, std::string(s, len));
    lua_pushboolean(L, ok);
    return 1;
}

/**
 * @brief Implements mep.job_close_stdin(id): closes a running job's stdin pipe.
 * @param L Lua state; arg 1 is the job id.
 * @return Number of values pushed (0).
 */
int l_job_close_stdin(lua_State *L) {
    int id = static_cast<int>(luaL_checkinteger(L, 1));
    JobManager::Instance().CloseStdin(id);
    return 0;
}

/**
 * @brief Implements mep.job_kill(id): terminates a running job.
 * @param L Lua state; arg 1 is the job id.
 * @return Number of values pushed (0).
 */
int l_job_kill(lua_State *L) {
    int id = static_cast<int>(luaL_checkinteger(L, 1));
    JobManager::Instance().Kill(id);
    return 0;
}

/**
 * @brief Implements mep.job_is_running(id): reports whether a job is still running.
 * @param L Lua state; arg 1 is the job id.
 * @return Number of values pushed (1: true if the job is still running).
 */
// --- YouTube player (Mode::Youtube) -----------------------------------------
// mep.youtube_toggle(): the tab-bar button's action (:MepYoutube,
// <leader>yt): hides an on-screen player (playback continues), else shows
// it in a split beside the current pane.
int l_youtube_toggle(lua_State *L) {
    GetEditor(L)->ToggleYoutube();
    return 0;
}
// mep.youtube_search(query): opens the player in the current pane (if it
// isn't already showing) and runs a search.
int l_youtube_search(lua_State *L) {
    const char *q = luaL_checkstring(L, 1);
    GetEditor(L)->OpenYoutubeInPlace(q);
    return 0;
}
// mep.youtube_play(url_or_id): likewise, then plays that video.
int l_youtube_play(lua_State *L) {
    const char *u = luaL_checkstring(L, 1);
    GetEditor(L)->OpenYoutubeInPlace(yt::CanonicalVideoUrl(u));
    return 0;
}
// mep.youtube_seek(seconds): jumps the playing video to that position
// (clamped to the video), like clicking the progress bar.
int l_youtube_seek(lua_State *L) {
    const double sec = luaL_checknumber(L, 1);
    Editor *ed = GetEditor(L);
    int id = ed->YoutubeBufferId();
    if (YoutubeSession *s = id >= 0 ? ed->GetYoutubeMutable(id) : nullptr) ed->YoutubeSeekTo(*s, sec);
    return 0;
}
// mep.youtube_state() -> table or nil: {query, results = {{id, title,
// channel, duration}}, selected (1-based), playing, paused, buffering,
// position, duration, title, url, volume, muted, status} for the
// workspace's player pane -- for scripts and agent-side verification.
int l_youtube_state(lua_State *L) {
    Editor *ed = GetEditor(L);
    int id = ed->YoutubeBufferId();
    YoutubeSession *s = id >= 0 ? ed->GetYoutubeMutable(id) : nullptr;
    if (!s) {
        lua_pushnil(L);
        return 1;
    }
    lua_newtable(L);
    lua_pushinteger(L, id);
    lua_setfield(L, -2, "buffer_id");
    // false while hidden by mep.youtube_toggle (playback carries on).
    lua_pushboolean(L, ed->IsBufferOnScreen(id));
    lua_setfield(L, -2, "visible");
    lua_pushstring(L, s->query.c_str());
    lua_setfield(L, -2, "query");
    lua_newtable(L);
    for (size_t i = 0; i < s->results.size(); i++) {
        const yt::SearchResult &r = s->results[i];
        lua_newtable(L);
        lua_pushstring(L, r.id.c_str());
        lua_setfield(L, -2, "id");
        lua_pushstring(L, r.url.c_str());
        lua_setfield(L, -2, "url");
        lua_pushstring(L, r.title.c_str());
        lua_setfield(L, -2, "title");
        lua_pushstring(L, r.channel.c_str());
        lua_setfield(L, -2, "channel");
        lua_pushnumber(L, r.duration_sec);
        lua_setfield(L, -2, "duration");
        lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
    }
    lua_setfield(L, -2, "results");
    lua_pushinteger(L, s->selected + 1);
    lua_setfield(L, -2, "selected");
    lua_pushboolean(L, s->searching);
    lua_setfield(L, -2, "searching");
    lua_pushboolean(L, s->playing);
    lua_setfield(L, -2, "playing");
    lua_pushboolean(L, s->paused);
    lua_setfield(L, -2, "paused");
    lua_pushboolean(L, s->buffering);
    lua_setfield(L, -2, "buffering");
    lua_pushboolean(L, s->resolving);
    lua_setfield(L, -2, "resolving");
    lua_pushnumber(L, s->position_sec);
    lua_setfield(L, -2, "position");
    lua_pushnumber(L, ed->YoutubeDuration(*s));
    lua_setfield(L, -2, "duration");
    lua_pushstring(L, s->now_title.c_str());
    lua_setfield(L, -2, "title");
    lua_pushstring(L, s->now_url.c_str());
    lua_setfield(L, -2, "url");
    lua_pushnumber(L, static_cast<double>(s->volume));
    lua_setfield(L, -2, "volume");
    lua_pushboolean(L, s->muted);
    lua_setfield(L, -2, "muted");
    // Pipeline internals, for diagnosing a stall from the agent socket:
    // which decoder is still running, what each buffer holds, and the
    // audio stream's own clock (what paces the video).
    lua_pushboolean(L, s->audio_open);
    lua_setfield(L, -2, "audio_open");
    lua_pushnumber(L, s->audio_open ? gfx::AudioStreamPlayedSeconds(s->audio) : 0.0);
    lua_setfield(L, -2, "audio_played");
    lua_pushinteger(L, s->audio_open ? static_cast<lua_Integer>(gfx::AudioStreamQueuedFrames(s->audio)) : 0);
    lua_setfield(L, -2, "audio_queued_frames");
    lua_pushinteger(L, s->player ? static_cast<lua_Integer>(s->player->QueuedAudioFrames()) : 0);
    lua_setfield(L, -2, "audio_pending_frames");
    lua_pushinteger(L, s->player ? static_cast<lua_Integer>(s->player->QueuedFrames()) : 0);
    lua_setfield(L, -2, "video_frames_ready");
    lua_pushinteger(L, static_cast<lua_Integer>(s->frames_shown));
    lua_setfield(L, -2, "video_frames_shown");
    lua_pushboolean(L, s->player ? s->player->VideoDone() : true);
    lua_setfield(L, -2, "video_done");
    lua_pushboolean(L, s->player ? s->player->AudioDone() : true);
    lua_setfield(L, -2, "audio_done");
    lua_pushboolean(L, s->ended);
    lua_setfield(L, -2, "ended");
    lua_pushnumber(L, s->start_sec);
    lua_setfield(L, -2, "start");
    lua_pushstring(L, s->status.c_str());
    lua_setfield(L, -2, "status");
    lua_pushinteger(L, s->frame_serial);
    lua_setfield(L, -2, "frame_serial");
    lua_pushboolean(L, s->audio_open);
    lua_setfield(L, -2, "audio_open");
    return 1;
}

int l_job_is_running(lua_State *L) {
    int id = static_cast<int>(luaL_checkinteger(L, 1));
    lua_pushboolean(L, JobManager::Instance().IsRunning(id));
    return 1;
}

// mep.ui_input(title, default_text, on_done [, opts]): vim.ui.input
// equivalent. on_done(text) on Enter, on_done() [nil] on Escape.
// opts is optional: {masked = true} (alias: {password = true}) renders
// the typed text as '*' in the prompt overlay -- for sensitive input
// like an API key -- while on_done still receives the real, unmasked
// text (the mask is a display-only substitution in main.cpp's
// DrawPromptOverlay, never applied to the underlying buffer).
/**
 * @brief Implements mep.ui_input(title, default_text, on_done [, opts]): shows a text prompt overlay and calls on_done with the entered text (or nothing on Escape).
 * @param L Lua state; arg 1 is the prompt title, arg 2 the default text, arg 3 the callback, optional arg 4 a table with masked/password.
 * @return Number of values pushed (0).
 */
int l_ui_input(lua_State *L) {
    const char *title = luaL_checkstring(L, 1);
    const char *def = luaL_optstring(L, 2, "");
    luaL_checktype(L, 3, LUA_TFUNCTION);
    lua_pushvalue(L, 3);
    int ref = luaL_ref(L, LUA_REGISTRYINDEX);
    bool masked = false;
    if (lua_gettop(L) >= 4 && lua_istable(L, 4)) {
        lua_getfield(L, 4, "masked");
        if (lua_toboolean(L, -1)) masked = true;
        lua_pop(L, 1);
        lua_getfield(L, 4, "password");
        if (lua_toboolean(L, -1)) masked = true;
        lua_pop(L, 1);
    }
    GetEditor(L)->BeginPrompt(title, def, ref, masked);
    return 0;
}

// mep.ui_confirm(message, default_yes, on_done): on_done(true/false) always.
/**
 * @brief Implements mep.ui_confirm(message, default_yes, on_done): shows a yes/no confirmation prompt and calls on_done with the choice.
 * @param L Lua state; arg 1 is the message, arg 2 the default choice, arg 3 the callback.
 * @return Number of values pushed (0).
 */
int l_ui_confirm(lua_State *L) {
    const char *msg = luaL_checkstring(L, 1);
    bool default_yes = lua_toboolean(L, 2);
    luaL_checktype(L, 3, LUA_TFUNCTION);
    lua_pushvalue(L, 3);
    int ref = luaL_ref(L, LUA_REGISTRYINDEX);
    GetEditor(L)->BeginConfirm(msg, default_yes, ref);
    return 0;
}

// mep.ui_select(items, title, on_done, opts): vim.ui.select equivalent (a
// simpler fixed-list chooser, distinct from the fuzzy mep.picker widget).
// on_done(1-indexed index) on Enter, on_done() [nil] on Escape. An item
// may contain '\n's, which DrawSelectOverlay draws as further rows of that
// same (single, still separately selectable) item -- a wrapped multi-line
// message stays one choice instead of becoming one choice per line.
// opts.on_key(key, 1-indexed highlighted item) receives every other
// printable key typed over the list; returning true from it closes the
// overlay without on_done firing (see HandleSelectInput). Ctrl-N/Ctrl-P
// move the highlight like j/k, so a handler never sees those either.
/**
 * @brief Implements mep.ui_select(items, title, on_done, opts): shows a fixed-list chooser and calls on_done with the chosen 1-indexed index (or nothing on Escape).
 * @param L Lua state; arg 1 is an array of item strings, arg 2 the title, arg 3 the callback, arg 4 an optional table with on_key.
 * @return Number of values pushed (0).
 */
int l_ui_select(lua_State *L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    const char *title = luaL_optstring(L, 2, "");
    luaL_checktype(L, 3, LUA_TFUNCTION);
    std::vector<std::string> items;
    lua_Integer n = static_cast<lua_Integer>(lua_rawlen(L, 1));
    for (lua_Integer i = 1; i <= n; i++) {
        lua_rawgeti(L, 1, i);
        items.emplace_back(luaL_checkstring(L, -1));
        lua_pop(L, 1);
    }
    int on_key_ref = 0;
    if (lua_istable(L, 4)) {
        lua_getfield(L, 4, "on_key");
        if (lua_isfunction(L, -1)) {
            on_key_ref = luaL_ref(L, LUA_REGISTRYINDEX);
        } else {
            lua_pop(L, 1);
        }
    }
    lua_pushvalue(L, 3);
    int ref = luaL_ref(L, LUA_REGISTRYINDEX);
    GetEditor(L)->BeginSelect(title, std::move(items), ref, on_key_ref);
    return 0;
}

// mep.float_preview(title, text): shows `text` (may embed '\n's, one
// line each) in a centered floating box -- DrawFloatFrame's box style,
// main.cpp's DrawPreviewOverlay -- dismissed by any keypress or a click.
// Read-only/informational, unlike ui_input/ui_confirm/ui_select above:
// no callback, nothing to decide. Added for git-gutter's hunk preview
// (NVIM_PARITY_PLAN.md Phase 17 gap) but deliberately generic/reusable.
/**
 * @brief Implements mep.float_preview(title, text): shows read-only text in a centered floating box, dismissed by any keypress or click.
 * @param L Lua state; arg 1 is the box title, arg 2 the text to show (may contain '\n').
 * @return Number of values pushed (0).
 */
int l_float_preview(lua_State *L) {
    const char *title = luaL_optstring(L, 1, "");
    size_t len = 0;
    const char *text = luaL_checklstring(L, 2, &len);
    Editor *ed = GetEditor(L);
    ed->BeginPreview(title, std::string(text, len));
    // opts.action_key / opts.action_hint / opts.on_action: one key the
    // box answers to instead of merely closing on -- see
    // Editor::SetPreviewAction.
    if (lua_gettop(L) >= 3 && lua_istable(L, 3)) {
        lua_getfield(L, 3, "action_key");
        const char *key = lua_tostring(L, -1);
        const int key_cp = (key && key[0]) ? static_cast<unsigned char>(key[0]) : 0;
        lua_pop(L, 1);
        lua_getfield(L, 3, "action_hint");
        const std::string hint = lua_tostring(L, -1) ? lua_tostring(L, -1) : "";
        lua_pop(L, 1);
        lua_getfield(L, 3, "on_action");
        int ref = 0;
        if (lua_isfunction(L, -1)) ref = luaL_ref(L, LUA_REGISTRYINDEX);
        else lua_pop(L, 1);
        if (key_cp != 0 && ref != 0) ed->SetPreviewAction(key_cp, hint, ref);
        else if (ref != 0) ed->Lua()->UnrefFunction(ref);
    }
    return 0;
}

// mep.float_preview_set_text(text): replaces the open box's text. For a
// box being filled by a streaming response -- reopening it per chunk
// with mep.float_preview would restack the mode it is covering.
/**
 * @brief Implements mep.float_preview_set_text(text): replaces the open float_preview box's text; a no-op when none is showing.
 * @param L Lua state; arg 1 is the new text.
 * @return Number of values pushed (0).
 */
int l_float_preview_set_text(lua_State *L) {
    size_t len = 0;
    const char *text = luaL_checklstring(L, 1, &len);
    GetEditor(L)->UpdatePreview(std::string(text, len));
    return 0;
}

// mep.float_preview_title() -> the title of the float_preview box showing
// right now, or nil when none is -- what a toggle binding checks to decide
// between closing its own box and opening it.
/**
 * @brief Implements mep.float_preview_title(): returns the open float_preview box's title, or nil when none is showing.
 * @param L Lua state.
 * @return Number of values pushed (1: the title string, or nil).
 */
int l_float_preview_title(lua_State *L) {
    const Editor *ed = GetEditor(L);
    if (!ed->IsPreviewOpen()) {
        lua_pushnil(L);
        return 1;
    }
    lua_pushstring(L, ed->PreviewTitle().c_str());
    return 1;
}

/**
 * @brief Implements mep.float_preview_close(): dismisses the open float_preview box, if any.
 * @param L Lua state.
 * @return Number of values pushed (0).
 */
int l_float_preview_close(lua_State *L) {
    GetEditor(L)->ClosePreview();
    return 0;
}

// mep.float_preview_leader_closed() -> title of the float_preview box the
// leader sequence now firing just dismissed (pressing <leader> over a box
// closes it and starts the sequence -- Editor::HandlePreviewInput), or nil.
// A toggle binding returns early when this names its own box, so typing
// its sequence over the box closes it instead of closing and reopening.
/**
 * @brief Implements mep.float_preview_leader_closed(): returns the title of the float_preview box the current leader sequence dismissed on its way in, or nil.
 * @param L Lua state.
 * @return Number of values pushed (1: the title string, or nil).
 */
int l_float_preview_leader_closed(lua_State *L) {
    const std::string &title = GetEditor(L)->PreviewClosedByLeader();
    if (title.empty()) lua_pushnil(L);
    else lua_pushstring(L, title.c_str());
    return 1;
}

// mep.buffer_delete(id, force?): drops buffer `id` (:bdelete's
// Editor::BufferDeleteById -- panes showing it fall back to another
// buffer). `force` (default false) discards unsaved changes. Used by the
// git panel to drop the COMMIT_EDITMSG buffer once its float has closed.
/**
 * @brief Implements mep.buffer_delete(id, force?): deletes a buffer by id.
 * @param L Lua state; arg 1 buffer id, optional arg 2 force (discard unsaved changes).
 * @return Number of values pushed (0).
 */
int l_buffer_delete(lua_State *L) {
    int id = static_cast<int>(luaL_checkinteger(L, 1));
    bool force = lua_toboolean(L, 2) != 0;
    GetEditor(L)->BufferDeleteForLua(id, force);
    return 0;
}

// mep.buffer_set_drag_resolver(buffer_id, fn): registers `fn(row) -> path
// or nil` as this buffer's "drag a row out onto a pane" hook (see
// Editor::SetBufferDragResolver's own comment, editor.h) -- e.g. the file
// tree buffer's row-to-path parser, or the Buffers sidebar's row-to-
// filename lookup, restoring/extending the drag-and-drop-to-open gesture
// for buffers that aren't a docked SidebarInstance (which gets it for
// free from g_sidebar_row_rects/SidebarLineWidgetId already). Pass fn as
// nil/false to unregister.
/**
 * @brief Implements mep.buffer_set_drag_resolver(buffer_id, fn): registers a row->path resolver so a buffer's own rows can be dragged onto a pane to open.
 * @param L Lua state; arg 1 buffer id, arg 2 the resolver function (or nil/false to unregister).
 * @return Number of values pushed (0).
 */
int l_buffer_set_drag_resolver(lua_State *L) {
    int id = static_cast<int>(luaL_checkinteger(L, 1));
    int ref = 0;
    if (lua_isfunction(L, 2)) {
        lua_pushvalue(L, 2);
        ref = luaL_ref(L, LUA_REGISTRYINDEX);
    }
    GetEditor(L)->SetBufferDragResolver(id, ref);
    return 0;
}

// mep.float_open(path, line?, opts?) -> bool: opens `path` in a floating
// editable pane centered over everything (Editor::OpenFloatPane; drawn by
// main.cpp's DrawFloatPane), cursor on 1-based `line` (default 1). Unlike
// float_preview below this is a real Pane over a real buffer -- every
// editing mode, :w, the mouse wheel all work inside it -- and it closes
// on Escape with nothing pending, :q/:close/:wq, or a click outside the
// box. opts.save_on_close (default true) writes the buffer on close if
// it was modified. opts.escape_dismiss (default true) is that Escape
// dismissal: set it false for a float whose typed content shouldn't be
// one stray Escape away from gone (the git commit message, aborted with
// mod1+d or :bd instead). Opened from a focused sidebar (the Todo
// panel's 'e'), closing returns focus to that sidebar row.
/**
 * @brief Implements mep.float_open(path, line?, opts?): opens a file in a floating editable pane.
 * @param L Lua state; arg 1 is the path, optional arg 2 the 1-based line, optional arg 3 an options table ({save_on_close=bool, escape_dismiss=bool, on_close=fn}).
 * @return Number of values pushed (1: true if the float opened).
 */
int l_float_open(lua_State *L) {
    size_t len = 0;
    const char *path = luaL_checklstring(L, 1, &len);
    int line = static_cast<int>(luaL_optinteger(L, 2, 1));
    bool save_on_close = true;
    bool escape_dismiss = true;
    int on_close_ref = 0;
    if (lua_istable(L, 3)) {
        lua_getfield(L, 3, "save_on_close");
        if (!lua_isnil(L, -1)) save_on_close = lua_toboolean(L, -1) != 0;
        lua_pop(L, 1);
        lua_getfield(L, 3, "escape_dismiss");
        if (!lua_isnil(L, -1)) escape_dismiss = lua_toboolean(L, -1) != 0;
        lua_pop(L, 1);
        // opts.on_close(saved): fired once the float is gone, `saved` =
        // this close wrote the buffer (so "opened, typed nothing, Escape"
        // arrives as false -- the git commit flow's cancel).
        lua_getfield(L, 3, "on_close");
        if (lua_isfunction(L, -1)) {
            on_close_ref = luaL_ref(L, LUA_REGISTRYINDEX);
        } else {
            lua_pop(L, 1);
        }
    }
    lua_pushboolean(L,
                    GetEditor(L)->OpenFloatPane(std::string(path, len), line - 1, save_on_close, on_close_ref, escape_dismiss));
    return 1;
}

/**
 * @brief Implements mep.float_close(): closes the floating editable pane if one is open.
 * @param L Lua state.
 * @return Number of values pushed (0).
 */
int l_float_close(lua_State *L) {
    GetEditor(L)->CloseFloatPane();
    return 0;
}

/**
 * @brief Implements mep.float_is_open(): reports whether a floating editable pane is open.
 * @param L Lua state.
 * @return Number of values pushed (1: boolean).
 */
int l_float_is_open(lua_State *L) {
    lua_pushboolean(L, GetEditor(L)->IsFloatPaneOpen());
    return 1;
}

// mep.hover_show(title, text): a small floating window anchored near the
// cursor (NVIM_PARITY_PLAN.md Phase 3's "hover tooltip" gap, closed) --
// unlike float_preview above, this does *not* take over input/mode: it's
// a passive overlay (Editor::hover_open_) that main.cpp draws on top of
// whatever mode is active, auto-dismissed by Editor::MaybeDismissHover
// the moment the cursor moves, Escape is pressed, or Normal mode is left.
// First real consumer: mep.lsp_hover() (main.cpp's kBuiltinLsp), which
// previously only surfaced hover text via mep.notify (a toast, not a
// floating popup). A truthy third argument opts out of the
// move/mode-change dismissal for the one consumer that cannot live with
// it, mep.lsp_signature_help's while-you-type parameter hint.
std::vector<PickerHlSpan> ReadPreviewSpans(lua_State *L, int idx);

/**
 * @brief Implements mep.hover_show(title, text[, sticky[, spans[, width]]]): shows a passive floating tooltip anchored near the
 * cursor, optionally sticky so that typing and cursor movement do not dismiss it.
 * @param L Lua state; arg 1 is the title, arg 2 the text, optional arg 3 whether the popup survives typing,
 * optional arg 4 highlight spans ({row, col_start, col_end, hl}, 1-based, exclusive end).
 * Optional arg 5 fixes the content width in columns (0 sizes to content).
 * Optional arg 6 reflows the content when its available width changes.
 * @return Number of values pushed (0).
 */
int l_hover_show(lua_State *L) {
    const char *title = luaL_optstring(L, 1, "");
    size_t len = 0;
    const char *text = luaL_checklstring(L, 2, &len);
    // The optional third argument (default false) is Editor::ShowHover's
    // `sticky`: keep the popup up through Insert mode and cursor
    // movement, for a parameter hint that is only useful mid-typing, and
    // leave closing it to the caller (mep.hover_close). See ShowHover.
    const bool sticky = lua_toboolean(L, 3) != 0;
    const int requested = static_cast<int>(luaL_optinteger(L, 5, 0));
    const int width = requested > 0 ? std::clamp(requested, 8, 240) : 0;
    const int formatted = width > 0 ? PythonDocColumns(width, gfx::GetScreenWidth(), GetCharWidthPx()) : 0;
    int reflow = 0;
    if (lua_isfunction(L, 6)) { lua_pushvalue(L, 6); reflow = luaL_ref(L, LUA_REGISTRYINDEX); }
    GetEditor(L)->ShowHover(title, std::string(text, len), sticky, ReadPreviewSpans(L, 4), width, formatted, reflow);
    return 0;
}

/** @brief Implements mep.python_doc_format(text[, width]): formats display documentation, never source code. */
int l_python_doc_format(lua_State *L) {
    size_t len = 0;
    const char *text = luaL_checklstring(L, 1, &len);
    const int width = static_cast<int>(luaL_optinteger(L, 2, 72));
    const std::string formatted = FormatPythonDoc(std::string(text, len), width);
    lua_pushlstring(L, formatted.data(), formatted.size());
    return 1;
}

/** @brief Implements mep.hover_text_width([width]): clamps the column budget to the current screen and font. */
int l_hover_text_width(lua_State *L) {
    const int width = static_cast<int>(luaL_optinteger(L, 1, 72));
    lua_pushinteger(L, PythonDocColumns(width, gfx::GetScreenWidth(), GetCharWidthPx()));
    return 1;
}

// mep.hover_close(): dismiss an open hover tooltip early (e.g. a new
// hover request superseding a still-open one).
/**
 * @brief Implements mep.hover_close(): dismisses an open hover tooltip.
 * @param L Lua state.
 * @return Number of values pushed (0).
 */
int l_hover_close(lua_State *L) {
    GetEditor(L)->CloseHover();
    return 0;
}

// mep.hover_is_open() -> bool. Lets a caller like mep.lsp_hover tell "K
// opened a fresh popup" from "K was pressed again while one's already
// showing" without keeping its own possibly-stale copy of that state.
/**
 * @brief Implements mep.hover_is_open(): reports whether a hover tooltip is currently showing.
 * @param L Lua state.
 * @return Number of values pushed (1: true if a hover tooltip is open).
 */
int l_hover_is_open(lua_State *L) {
    lua_pushboolean(L, GetEditor(L)->IsHoverOpen());
    return 1;
}

// mep.hover_focus_enter(): moves the cursor into the open hover popup's
// own text (Mode::HoverFocus) so it can be navigated/selected/yanked like
// a normal buffer -- see Mode::HoverFocus's doc comment (editor.h) and
// Editor::HandleHoverFocusInput. No-op if hover isn't open.
/**
 * @brief Implements mep.hover_focus_enter(): moves the cursor into the open hover popup's text so it can be navigated/yanked; a no-op if hover isn't open.
 * @param L Lua state.
 * @return Number of values pushed (0).
 */
int l_hover_focus_enter(lua_State *L) {
    GetEditor(L)->EnterHoverFocus();
    return 0;
}

// mep.ns_create(name) -> id. Stable per name (nvim_create_namespace-like).
/**
 * @brief Implements mep.ns_create(name): looks up (or creates) a stable decoration namespace id for a given name.
 * @param L Lua state; arg 1 is the namespace name.
 * @return Number of values pushed (1: the namespace id).
 */
int l_ns_create(lua_State *L) {
    const char *name = luaL_checkstring(L, 1);
    lua_pushinteger(L, GetEditor(L)->CreateNamespace(name));
    return 1;
}

// mep.ns_decorations(ns) -> array of strings: every decoration of `ns` in
// the current buffer, in insertion order, each as one line holding all of
// its fields but its id (row first). For tests that compare two ways of
// producing a namespace's decorations -- MepmlScan's patch against its
// full scan, say -- where insertion order within a row is what the
// renderer sees and the ids never match.
/**
 * @brief Implements mep.ns_decorations(ns): the current buffer's decorations in `ns`, one descriptive string each.
 * @param L Lua state; arg 1 is the namespace id.
 * @return Number of values pushed (1: an array of strings).
 */
int l_ns_decorations(lua_State *L) {
    const int ns = static_cast<int>(luaL_checkinteger(L, 1));
    const auto &all = GetEditor(L)->CurrentBufferDecorations();
    auto it = all.find(ns);
    const size_t count = it == all.end() ? 0 : it->second.size();
    lua_createtable(L, static_cast<int>(count), 0);
    for (size_t i = 0; i < count; ++i) {
        const Decoration &d = it->second[i];
        char nums[256];
        std::snprintf(nums, sizeof nums, "%d|%d|%d|%d|%d%d%d%d|%d%d|%d|%d|%d%d%d%d|%g|%g", d.row, d.col_start, d.col_end,
                      d.priority, d.whole_line, d.underline, d.bold, d.italic, d.virt_overlay, d.virt_text_eol,
                      d.sign_badge, d.strikethrough, d.has_swatch, d.has_fg_color, d.conceal, d.bg_fill,
                      static_cast<double>(d.virt_scale), static_cast<double>(d.virt_raise));
        const std::string line = std::string(nums) + "|" + d.hl_group + "|" + d.virt_text + "|" + d.virt_text_hl + "|" +
                                 d.sign + "|" + d.sign_hl + "|" + d.sign_shape + "|" + d.virt_family;
        lua_pushlstring(L, line.data(), line.size());
        lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
    }
    return 1;
}

/**
 * @brief Implements mep.ns_clear(ns): removes every decoration previously added under a namespace id.
 * @param L Lua state; arg 1 is the namespace id.
 * @return Number of values pushed (0).
 */
int l_ns_clear(lua_State *L) {
    int ns = static_cast<int>(luaL_checkinteger(L, 1));
    GetEditor(L)->ClearNamespace(ns);
    return 0;
}

// mep.deco_add(ns, opts) -> id. opts: row (1-indexed, required),
// col_start/col_end (1-indexed, exclusive end), whole_line, hl_group,
// underline (draw a thin underline under [col_start, col_end) using
// hl_group's color instead of recoloring the span's text; ignored if
// whole_line is set), virt_text, virt_text_hl, virt_overlay, sign
// (single-char string), sign_hl, priority.
// Shared by l_deco_add and l_buffer_deco_add (Part VI Phase 27 needed the
// latter -- terminal/Run/REPL output streams into a background buffer
// that isn't necessarily the active pane's).
/**
 * @brief Parses a decoration options table (row, col_start/col_end, styling flags, hl_group, virtual text, sign, priority, color swatch) into a Decoration struct. Shared by l_deco_add and l_buffer_deco_add.
 * @param L Lua state.
 * @param idx Stack index of the options table.
 * @return The populated Decoration.
 */
Decoration ReadDecorationTable(lua_State *L, int idx) {
    Decoration d;
    lua_getfield(L, idx, "row");
    d.row = static_cast<int>(luaL_optinteger(L, -1, 1)) - 1;
    lua_pop(L, 1);
    lua_getfield(L, idx, "col_start");
    d.col_start = static_cast<int>(luaL_optinteger(L, -1, 1)) - 1;
    lua_pop(L, 1);
    lua_getfield(L, idx, "col_end");
    d.col_end = static_cast<int>(luaL_optinteger(L, -1, d.col_start + 1)) - 1;
    lua_pop(L, 1);
    lua_getfield(L, idx, "whole_line");
    d.whole_line = lua_toboolean(L, -1);
    lua_pop(L, 1);
    lua_getfield(L, idx, "underline");
    d.underline = lua_toboolean(L, -1);
    lua_pop(L, 1);
    lua_getfield(L, idx, "bold");
    d.bold = lua_toboolean(L, -1);
    lua_pop(L, 1);
    lua_getfield(L, idx, "italic");
    d.italic = lua_toboolean(L, -1);
    lua_pop(L, 1);
    lua_getfield(L, idx, "strikethrough");
    d.strikethrough = lua_toboolean(L, -1);
    lua_pop(L, 1);
    lua_getfield(L, idx, "hl_group");
    if (lua_isstring(L, -1)) d.hl_group = lua_tostring(L, -1);
    lua_pop(L, 1);
    lua_getfield(L, idx, "virt_text");
    if (lua_isstring(L, -1)) d.virt_text = lua_tostring(L, -1);
    lua_pop(L, 1);
    lua_getfield(L, idx, "virt_text_hl");
    if (lua_isstring(L, -1)) d.virt_text_hl = lua_tostring(L, -1);
    lua_pop(L, 1);
    lua_getfield(L, idx, "virt_overlay");
    d.virt_overlay = lua_toboolean(L, -1);
    lua_pop(L, 1);
    lua_getfield(L, idx, "virt_text_eol");
    d.virt_text_eol = lua_toboolean(L, -1);
    lua_pop(L, 1);
    lua_getfield(L, idx, "sign");
    if (lua_isstring(L, -1)) d.sign = lua_tostring(L, -1);
    lua_pop(L, 1);
    lua_getfield(L, idx, "sign_hl");
    if (lua_isstring(L, -1)) d.sign_hl = lua_tostring(L, -1);
    lua_pop(L, 1);
    lua_getfield(L, idx, "sign_shape");
    if (lua_isstring(L, -1)) d.sign_shape = lua_tostring(L, -1);
    lua_pop(L, 1);
    lua_getfield(L, idx, "sign_badge");
    d.sign_badge = lua_toboolean(L, -1);
    lua_pop(L, 1);
    lua_getfield(L, idx, "priority");
    d.priority = static_cast<int>(luaL_optinteger(L, -1, 0));
    lua_pop(L, 1);
    // color = {r, g, b}: a colorizer swatch (Phase 13) -- a literal RGB
    // square drawn at col_start, bypassing the named-highlight-group
    // system (hl_group) entirely, since the point is showing the *exact*
    // parsed color rather than its nearest theme role.
    lua_getfield(L, idx, "color");
    if (lua_istable(L, -1)) {
        d.has_swatch = true;
        lua_rawgeti(L, -1, 1);
        d.swatch_color.r = static_cast<unsigned char>(luaL_optinteger(L, -1, 0));
        lua_pop(L, 1);
        lua_rawgeti(L, -1, 2);
        d.swatch_color.g = static_cast<unsigned char>(luaL_optinteger(L, -1, 0));
        lua_pop(L, 1);
        lua_rawgeti(L, -1, 3);
        d.swatch_color.b = static_cast<unsigned char>(luaL_optinteger(L, -1, 0));
        lua_pop(L, 1);
    }
    lua_pop(L, 1);
    return d;
}

/**
 * @brief Implements mep.deco_add(ns, opts): adds a decoration (highlight/virtual text/sign) under a namespace and returns its id.
 * @param L Lua state; arg 1 is the namespace id, arg 2 the decoration options table.
 * @return Number of values pushed (1: the new decoration's id).
 */
int l_deco_add(lua_State *L) {
    int ns = static_cast<int>(luaL_checkinteger(L, 1));
    luaL_checktype(L, 2, LUA_TTABLE);
    Decoration d = ReadDecorationTable(L, 2);
    lua_pushinteger(L, GetEditor(L)->AddDecoration(ns, d));
    return 1;
}

// mep.ts_captures(filetype, text[, cache_key]) -> array of {row, col_start, col_end,
// capture} (1-indexed row/col_start, col_end exclusive -- same
// convention mep.deco_add's opts table expects), or nil if no
// Treesitter grammar is vendored for `filetype` (see treesitter.cpp).
// The caller (kBuiltinSyntax's mep.syntax_highlight in main.cpp) maps
// each `capture` name to a highlight group and feeds it straight into
// mep.deco_add, exactly like the hand-rolled lexer it upgrades.
/**
 * @brief Implements mep.ts_captures(filetype, text[, cache_key]): runs the vendored Treesitter grammar (if any) for a filetype over source text.
 * @param L Lua state; arg 1 is the filetype, arg 2 the source text, optional arg 3 an independent parse cache key.
 * @return Number of values pushed (1: array of {row, col_start, col_end, capture} spans, or nil if no grammar is vendored).
 */
int l_ts_captures(lua_State *L) {
    const char *filetype = luaL_checkstring(L, 1);
    size_t len = 0;
    const char *text = luaL_checklstring(L, 2, &len);
    if (!TreesitterHasGrammar(filetype)) {
        lua_pushnil(L);
        return 1;
    }
    const char *cache_key = luaL_optstring(L, 3, "");
    std::vector<TSHighlightSpan> spans = TreesitterHighlight(filetype, std::string(text, len), cache_key);
    lua_createtable(L, static_cast<int>(spans.size()), 0);
    for (size_t i = 0; i < spans.size(); i++) {
        lua_createtable(L, 0, 4);
        lua_pushinteger(L, spans[i].row + 1);
        lua_setfield(L, -2, "row");
        lua_pushinteger(L, spans[i].col_start + 1);
        lua_setfield(L, -2, "col_start");
        lua_pushinteger(L, spans[i].col_end + 1);
        lua_setfield(L, -2, "col_end");
        lua_pushlstring(L, spans[i].capture.c_str(), spans[i].capture.size());
        lua_setfield(L, -2, "capture");
        lua_rawseti(L, -2, static_cast<int>(i + 1));
    }
    return 1;
}

// mep.todo_scan_matches() -> array of {row, col_start, col_end, kw}
// (1-indexed row/col_start, col_end exclusive, same convention as
// mep.ts_captures/mep.deco_add above) for every TODO/FIXME/HACK/NOTE
// occurrence in the current buffer. kBuiltinTodo's mep.todo_mark_buffer
// (main.cpp) maps each match's `kw` to a glyph/hl via the user-configurable
// mep.todoscan_keywords table and calls mep.deco_add -- the buffer scan
// itself lives in Editor::TodoScanMatches (editor.cpp).
/**
 * @brief Implements mep.todo_scan_matches(): scans the current buffer for TODO/FIXME/HACK/NOTE-style markers.
 * @param L Lua state.
 * @return Number of values pushed (1: array of {row, col_start, col_end, kw} matches).
 */
int l_todo_scan_matches(lua_State *L) {
    std::vector<Editor::TodoMatch> matches = GetEditor(L)->TodoScanMatches();
    lua_createtable(L, static_cast<int>(matches.size()), 0);
    for (size_t i = 0; i < matches.size(); i++) {
        lua_createtable(L, 0, 4);
        lua_pushinteger(L, matches[i].row + 1);
        lua_setfield(L, -2, "row");
        lua_pushinteger(L, matches[i].col_start + 1);
        lua_setfield(L, -2, "col_start");
        lua_pushinteger(L, matches[i].col_end + 1);
        lua_setfield(L, -2, "col_end");
        lua_pushlstring(L, matches[i].keyword.data(), matches[i].keyword.size());
        lua_setfield(L, -2, "kw");
        lua_rawseti(L, -2, static_cast<int>(i + 1));
    }
    return 1;
}

// mep.dap_toggle_breakpoint(): see Editor::DapToggleBreakpoint.
/**
 * @brief Implements mep.dap_toggle_breakpoint(): toggles a debugger breakpoint at the cursor's current line.
 * @param L Lua state.
 * @return Number of values pushed (0).
 */
int l_dap_toggle_breakpoint(lua_State *L) {
    GetEditor(L)->DapToggleBreakpoint();
    return 0;
}

// mep.dap_breakpoint_lines(filename) -> array of 1-indexed line numbers
// (Editor::DapBreakpointLines) -- kBuiltinDap's mep.dap_start (main.cpp)
// wraps each into a DAP {line = ...} object for the setBreakpoints
// request, once its own 'initialized' notification handler fires.
/**
 * @brief Implements mep.dap_breakpoint_lines(filename): lists the breakpoint line numbers set for a file.
 * @param L Lua state; arg 1 is the filename.
 * @return Number of values pushed (1: array of 1-indexed line numbers).
 */
int l_dap_breakpoint_lines(lua_State *L) {
    const char *filename = luaL_checkstring(L, 1);
    std::vector<int> lines = GetEditor(L)->DapBreakpointLines(filename);
    lua_createtable(L, static_cast<int>(lines.size()), 0);
    for (size_t i = 0; i < lines.size(); i++) {
        lua_pushinteger(L, lines[i]);
        lua_rawseti(L, -2, static_cast<int>(i + 1));
    }
    return 1;
}

// mep.termsend_register(source, target) -> bool: see Editor::TermsendRegister
// (notifies + returns false itself if `target` isn't a live terminal buffer).
/**
 * @brief Implements mep.termsend_register(source, target): registers a source buffer's default termsend target.
 * @param L Lua state; arg 1 is the source buffer id, arg 2 the target terminal buffer id.
 * @return Number of values pushed (1: false if target isn't a live terminal buffer).
 */
int l_termsend_register(lua_State *L) {
    int source = static_cast<int>(luaL_checkinteger(L, 1));
    int target = static_cast<int>(luaL_checkinteger(L, 2));
    lua_pushboolean(L, GetEditor(L)->TermsendRegister(source, target));
    return 1;
}

// mep.termsend_target(source) -> target buffer id, or nil if none
// registered or its registered target is no longer a live terminal buffer.
/**
 * @brief Implements mep.termsend_target(source): looks up the registered termsend target buffer for a source buffer.
 * @param L Lua state; arg 1 is the source buffer id.
 * @return Number of values pushed (1: the target buffer id, or nil if none registered or the target is no longer a live terminal).
 */
int l_termsend_target(lua_State *L) {
    int source = static_cast<int>(luaL_checkinteger(L, 1));
    int target = GetEditor(L)->TermsendTarget(source);
    if (target <= 0) {
        lua_pushnil(L);
        return 1;
    }
    lua_pushinteger(L, target);
    return 1;
}

/**
 * @brief Implements mep.termsend_unregister(source): removes a source buffer's registered termsend target.
 * @param L Lua state; arg 1 is the source buffer id.
 * @return Number of values pushed (0).
 */
int l_termsend_unregister(lua_State *L) {
    int source = static_cast<int>(luaL_checkinteger(L, 1));
    GetEditor(L)->TermsendUnregister(source);
    return 0;
}

// mep.termsend_candidates() -> array of terminal buffer ids currently
// shown by a pane in the active tab (Editor::TermsendCandidates) -- what
// kBuiltinTermSend's registration prompt offers as its default.
/**
 * @brief Implements mep.termsend_candidates(): lists terminal buffer ids currently shown by a pane in the active tab.
 * @param L Lua state.
 * @return Number of values pushed (1: array of terminal buffer ids).
 */
int l_termsend_candidates(lua_State *L) {
    std::vector<int> ids = GetEditor(L)->TermsendCandidates();
    lua_createtable(L, static_cast<int>(ids.size()), 0);
    for (size_t i = 0; i < ids.size(); i++) {
        lua_pushinteger(L, ids[i]);
        lua_rawseti(L, -2, static_cast<int>(i + 1));
    }
    return 1;
}

// mep.activity_todo_load(path) -> array of {done=bool, text=string,
// line=int, level=int, keyword=string}: see Editor::ActivityTodoLoad.
// `line` is the 1-indexed line of the item's headline in an org file (nil
// for the legacy line format), the identity mep.activity_todo_save uses to
// match an item back to its headline; `level` lets the panel indent
// subtasks.
/**
 * @brief Implements mep.activity_todo_load(path): loads an activity todo list from a file.
 * @param L Lua state; arg 1 is the file path.
 * @return Number of values pushed (1: array of {done=, text=, line=, level=, keyword=} items).
 */
int l_activity_todo_load(lua_State *L) {
    const char *path = luaL_checkstring(L, 1);
    std::vector<Editor::ActivityTodoItem> items = GetEditor(L)->ActivityTodoLoad(path);
    lua_createtable(L, static_cast<int>(items.size()), 0);
    for (size_t i = 0; i < items.size(); i++) {
        lua_createtable(L, 0, 5);
        lua_pushboolean(L, items[i].done);
        lua_setfield(L, -2, "done");
        lua_pushlstring(L, items[i].text.data(), items[i].text.size());
        lua_setfield(L, -2, "text");
        if (items[i].line >= 0) {
            lua_pushinteger(L, items[i].line + 1);
            lua_setfield(L, -2, "line");
        }
        lua_pushinteger(L, items[i].level);
        lua_setfield(L, -2, "level");
        lua_pushlstring(L, items[i].keyword.data(), items[i].keyword.size());
        lua_setfield(L, -2, "keyword");
        lua_rawseti(L, -2, static_cast<int>(i + 1));
    }
    return 1;
}

// mep.activity_todo_save(path, items): `items` is an array of {done=,
// text=, line=?} -- `line` (1-indexed, as loaded) ties an item to its org
// headline; an item without one is a new entry to append.
/**
 * @brief Implements mep.activity_todo_save(path, items): writes an activity todo list back to a file.
 * @param L Lua state; arg 1 is the file path, arg 2 an array of {done=, text=, line=?} items.
 * @return Number of values pushed (0).
 */
int l_activity_todo_save(lua_State *L) {
    const char *path = luaL_checkstring(L, 1);
    luaL_checktype(L, 2, LUA_TTABLE);
    std::vector<Editor::ActivityTodoItem> items;
    lua_Integer n = static_cast<lua_Integer>(lua_rawlen(L, 2));
    for (lua_Integer i = 1; i <= n; i++) {
        lua_rawgeti(L, 2, i);
        luaL_checktype(L, -1, LUA_TTABLE);
        Editor::ActivityTodoItem item;
        lua_getfield(L, -1, "done");
        item.done = lua_toboolean(L, -1);
        lua_pop(L, 1);
        lua_getfield(L, -1, "text");
        if (lua_isstring(L, -1)) item.text = lua_tostring(L, -1);
        lua_pop(L, 1);
        lua_getfield(L, -1, "line");
        if (lua_isinteger(L, -1)) item.line = static_cast<int>(lua_tointeger(L, -1)) - 1;
        lua_pop(L, 1);
        lua_pop(L, 1);  // the item table itself
        items.push_back(std::move(item));
    }
    GetEditor(L)->ActivityTodoSave(path, items);
    return 0;
}

// mep.activity_todo_clock_status(path) -> nil when no clock is open in
// the org file, else {line = 1-indexed headline line (the same identity
// mep.activity_todo_load's items carry), start_ts = the CLOCK stamp's
// text, start = that stamp as local-time Unix seconds, title = the
// headline's title}. See Editor::ActivityTodoClockStatus.
/**
 * @brief Implements mep.activity_todo_clock_status(path): reports the running clock in an org todo file.
 * @param L Lua state; arg 1 is the org file path.
 * @return Number of values pushed (1: a {line, start_ts, start, title} table, or nil when no clock is open).
 */
int l_activity_todo_clock_status(lua_State *L) {
    const char *path = luaL_checkstring(L, 1);
    Editor::ActivityTodoClock clock = GetEditor(L)->ActivityTodoClockStatus(path);
    if (clock.line < 0) {
        lua_pushnil(L);
        return 1;
    }
    lua_createtable(L, 0, 4);
    lua_pushinteger(L, clock.line + 1);
    lua_setfield(L, -2, "line");
    lua_pushlstring(L, clock.start_ts.data(), clock.start_ts.size());
    lua_setfield(L, -2, "start_ts");
    lua_pushinteger(L, clock.start_epoch);
    lua_setfield(L, -2, "start");
    lua_pushlstring(L, clock.title.data(), clock.title.size());
    lua_setfield(L, -2, "title");
    return 1;
}

// mep.activity_todo_clock_start(path, line) -> the start's Unix seconds
// (the exact second, where the CLOCK stamp itself only keeps the minute),
// or nil if nothing was written (a clock already open in the file, `line`
// not a headline, or not an org file). `line` is 1-indexed.
/**
 * @brief Implements mep.activity_todo_clock_start(path, line): starts a clock under a headline of an org todo file.
 * @param L Lua state; arg 1 is the org file path, arg 2 the 1-indexed headline line.
 * @return Number of values pushed (1: the start time as Unix seconds, or nil on refusal).
 */
int l_activity_todo_clock_start(lua_State *L) {
    const char *path = luaL_checkstring(L, 1);
    int line = static_cast<int>(luaL_checkinteger(L, 2)) - 1;
    const long long now = static_cast<long long>(std::time(nullptr));
    if (!GetEditor(L)->ActivityTodoClockStart(path, line)) {
        lua_pushnil(L);
        return 1;
    }
    lua_pushinteger(L, now);
    return 1;
}

// mep.activity_todo_clock_stop(path) -> elapsed whole minutes, or nil
// when no clock was open.
/**
 * @brief Implements mep.activity_todo_clock_stop(path): closes the running clock in an org todo file.
 * @param L Lua state; arg 1 is the org file path.
 * @return Number of values pushed (1: the elapsed whole minutes, or nil when no clock was open).
 */
int l_activity_todo_clock_stop(lua_State *L) {
    const char *path = luaL_checkstring(L, 1);
    int minutes = GetEditor(L)->ActivityTodoClockStop(path);
    if (minutes < 0) {
        lua_pushnil(L);
        return 1;
    }
    lua_pushinteger(L, minutes);
    return 1;
}

// mep.activity_todo_retitle(path, line, text) -> bool: rewrites the
// 1-indexed keyworded headline's title, keeping keyword/priority/tags.
/**
 * @brief Implements mep.activity_todo_retitle(path, line, text): retitles a headline of an org todo file.
 * @param L Lua state; arg 1 is the org file path, arg 2 the 1-indexed headline line, arg 3 the new title.
 * @return Number of values pushed (1: true if the headline was rewritten).
 */
int l_activity_todo_retitle(lua_State *L) {
    const char *path = luaL_checkstring(L, 1);
    int line = static_cast<int>(luaL_checkinteger(L, 2)) - 1;
    size_t len = 0;
    const char *text = luaL_checklstring(L, 3, &len);
    lua_pushboolean(L, GetEditor(L)->ActivityTodoRetitle(path, line, std::string(text, len)));
    return 1;
}

// mep.activity_todo_archive(path, line) -> bool: tags the 1-indexed
// keyworded headline :ARCHIVE: so the Todo panel stops listing it (and
// its subtree); the headline itself stays in the file untouched otherwise.
/**
 * @brief Implements mep.activity_todo_archive(path, line): archives a headline of an org todo file.
 * @param L Lua state; arg 1 is the org file path, arg 2 the 1-indexed headline line.
 * @return Number of values pushed (1: true if the headline was rewritten).
 */
int l_activity_todo_archive(lua_State *L) {
    const char *path = luaL_checkstring(L, 1);
    int line = static_cast<int>(luaL_checkinteger(L, 2)) - 1;
    lua_pushboolean(L, GetEditor(L)->ActivityTodoArchive(path, line));
    return 1;
}

// mep.activity_todo_move(path, line, delta) -> new 1-indexed line, or nil:
// swaps the 1-indexed keyworded headline's whole subtree with its previous
// (delta < 0) or next (delta > 0) sibling, reordering the checklist.
/**
 * @brief Implements mep.activity_todo_move(path, line, delta): reorders a headline of an org todo file among its siblings.
 * @param L Lua state; arg 1 is the org file path, arg 2 the 1-indexed headline line, arg 3 the direction (-1 or 1).
 * @return Number of values pushed (1: the moved headline's new 1-indexed line, or nil if it didn't move).
 */
int l_activity_todo_move(lua_State *L) {
    const char *path = luaL_checkstring(L, 1);
    int line = static_cast<int>(luaL_checkinteger(L, 2)) - 1;
    int delta = static_cast<int>(luaL_checkinteger(L, 3));
    int new_line = GetEditor(L)->ActivityTodoMove(path, line, delta);
    if (new_line < 0) {
        lua_pushnil(L);
    } else {
        lua_pushinteger(L, new_line + 1);
    }
    return 1;
}

// mep.active_todo_set(text, start) / mep.active_todo_set(nil): what the
// status bar's todo chip shows -- `text` with a live timer counting from
// `start` (Unix seconds), or the red "[No active TODO]" state when nil.
/**
 * @brief Implements mep.active_todo_set(text, start): sets (or, with nil, clears) the status bar's active-todo chip.
 * @param L Lua state; arg 1 is the todo title or nil, arg 2 the clock start as Unix seconds (defaults to now).
 * @return Number of values pushed (0).
 */
int l_active_todo_set(lua_State *L) {
    if (lua_isnoneornil(L, 1)) {
        GetEditor(L)->ClearActiveTodo();
        return 0;
    }
    size_t len = 0;
    const char *text = luaL_checklstring(L, 1, &len);
    long long start = luaL_optinteger(L, 2, static_cast<lua_Integer>(std::time(nullptr)));
    GetEditor(L)->SetActiveTodo(std::string(text, len), start);
    return 0;
}

// mep.setenv(name, value)/mep.unsetenv(name): set or clear a variable in
// mep's own process environment -- kBuiltinDirenv's way of actually
// applying (or reverting) a project's `direnv export json` output. A job
// or terminal spawned afterward (Job's fork()+execvp(), job.cpp) inherits
// the ambient process environment automatically, so nothing else needs to
// plumb this through explicitly; anything already running when this is
// called keeps its own already-inherited copy, same as a real shell.
/**
 * @brief Implements mep.setenv(name, value): sets a variable in this process's environment.
 * @param L Lua state; arg 1 the variable name, arg 2 its value.
 * @return Number of values pushed (0).
 */
int l_setenv(lua_State *L) {
    const char *name = luaL_checkstring(L, 1);
    const char *value = luaL_checkstring(L, 2);
    ::setenv(name, value, 1);
    return 0;
}

/**
 * @brief Implements mep.unsetenv(name): clears a variable from this process's environment.
 * @param L Lua state; arg 1 the variable name.
 * @return Number of values pushed (0).
 */
int l_unsetenv(lua_State *L) {
    const char *name = luaL_checkstring(L, 1);
    ::unsetenv(name);
    return 0;
}

// mep.direnv_set_active(active): what the status bar's direnv chip shows
// -- see Editor::SetDirenvActive.
/**
 * @brief Implements mep.direnv_set_active(active): sets the status bar's direnv chip state.
 * @param L Lua state; arg 1 whether direnv's environment is currently applied.
 * @return Number of values pushed (0).
 */
int l_direnv_set_active(lua_State *L) {
    bool active = lua_toboolean(L, 1) != 0;
    GetEditor(L)->SetDirenvActive(active);
    return 0;
}

// mep.direnv_set_pending(pending) / mep.direnv_pending(): whether a
// `direnv export` is in flight -- see Editor::SetDirenvPending.
/**
 * @brief Implements mep.direnv_set_pending(pending): marks a direnv export as in flight (notebook runs wait).
 * @param L Lua state; arg 1 whether an export is running.
 * @return Number of values pushed (0).
 */
int l_direnv_set_pending(lua_State *L) {
    GetEditor(L)->SetDirenvPending(lua_toboolean(L, 1) != 0);
    return 0;
}

/**
 * @brief Implements mep.direnv_pending(): whether a direnv export is in flight.
 * @param L Lua state.
 * @return Number of values pushed (1).
 */
int l_direnv_pending(lua_State *L) {
    lua_pushboolean(L, GetEditor(L)->DirenvPending() ? 1 : 0);
    return 1;
}

// mep.activity_test_failure_lines(output) -> array of {index, line}
// (1-indexed): see Editor::ActivityTestFailureLines.
/**
 * @brief Implements mep.activity_test_failure_lines(output): scans test-runner output lines for failure locations.
 * @param L Lua state; arg 1 is an array of output line strings.
 * @return Number of values pushed (1: array of {index, line} matches, 1-indexed).
 */
int l_activity_test_failure_lines(lua_State *L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    std::vector<std::string> output;
    lua_Integer n = static_cast<lua_Integer>(lua_rawlen(L, 1));
    for (lua_Integer i = 1; i <= n; i++) {
        lua_rawgeti(L, 1, i);
        output.emplace_back(lua_isstring(L, -1) ? lua_tostring(L, -1) : "");
        lua_pop(L, 1);
    }
    std::vector<Editor::ActivityTestFailureLine> fails = GetEditor(L)->ActivityTestFailureLines(output);
    lua_createtable(L, static_cast<int>(fails.size()), 0);
    for (size_t i = 0; i < fails.size(); i++) {
        lua_createtable(L, 0, 2);
        lua_pushinteger(L, fails[i].index);
        lua_setfield(L, -2, "index");
        lua_pushlstring(L, fails[i].line.data(), fails[i].line.size());
        lua_setfield(L, -2, "line");
        lua_rawseti(L, -2, static_cast<int>(i + 1));
    }
    return 1;
}

namespace {
// One meptest::CtestResult as {name, status, detail, seconds, output}.
void PushCtestResult(lua_State *L, const meptest::CtestResult &r) {
    lua_createtable(L, 0, 5);
    lua_pushlstring(L, r.name.data(), r.name.size());
    lua_setfield(L, -2, "name");
    lua_pushlstring(L, r.status.data(), r.status.size());
    lua_setfield(L, -2, "status");
    lua_pushlstring(L, r.detail.data(), r.detail.size());
    lua_setfield(L, -2, "detail");
    lua_pushnumber(L, r.seconds);
    lua_setfield(L, -2, "seconds");
    lua_createtable(L, static_cast<int>(r.output.size()), 0);
    for (size_t i = 0; i < r.output.size(); i++) {
        lua_pushlstring(L, r.output[i].data(), r.output[i].size());
        lua_rawseti(L, -2, static_cast<int>(i + 1));
    }
    lua_setfield(L, -2, "output");
}

void PushCtestStrings(lua_State *L, const std::vector<std::string> &items) {
    lua_createtable(L, static_cast<int>(items.size()), 0);
    for (size_t i = 0; i < items.size(); i++) {
        lua_pushlstring(L, items[i].data(), items[i].size());
        lua_rawseti(L, -2, static_cast<int>(i + 1));
    }
}

// The array of strings at stack index `idx` (anything else in it is "").
std::vector<std::string> CheckLuaLines(lua_State *L, int idx) {
    luaL_checktype(L, idx, LUA_TTABLE);
    std::vector<std::string> lines;
    lua_Integer n = static_cast<lua_Integer>(lua_rawlen(L, idx));
    for (lua_Integer i = 1; i <= n; i++) {
        lua_rawgeti(L, idx, i);
        lines.emplace_back(lua_isstring(L, -1) ? lua_tostring(L, -1) : "");
        lua_pop(L, 1);
    }
    return lines;
}
}  // namespace

// mep.ctest_parse_list(json) -> array of {name, command, working_dir,
// labels, target}, or nil when `json` isn't `ctest --show-only=json-v1`
// output: see meptest::ParseCtestList. `target` is meptest::CtestBuildTarget.
/**
 * @brief Implements mep.ctest_parse_list(json): parses ctest's JSON test listing.
 * @param L Lua state; arg 1 is the text `ctest --show-only=json-v1` printed.
 * @return Number of values pushed (1: array of test tables, or nil if not a ctest listing).
 */
int l_ctest_parse_list(lua_State *L) {
    size_t len = 0;
    const char *s = luaL_checklstring(L, 1, &len);
    std::vector<meptest::CtestTest> tests;
    if (!meptest::ParseCtestList(std::string(s, len), &tests)) {
        lua_pushnil(L);
        return 1;
    }
    lua_createtable(L, static_cast<int>(tests.size()), 0);
    for (size_t i = 0; i < tests.size(); i++) {
        const meptest::CtestTest &t = tests[i];
        lua_createtable(L, 0, 5);
        lua_pushlstring(L, t.name.data(), t.name.size());
        lua_setfield(L, -2, "name");
        PushCtestStrings(L, t.command);
        lua_setfield(L, -2, "command");
        lua_pushlstring(L, t.working_dir.data(), t.working_dir.size());
        lua_setfield(L, -2, "working_dir");
        PushCtestStrings(L, t.labels);
        lua_setfield(L, -2, "labels");
        std::string target = meptest::CtestBuildTarget(t);
        lua_pushlstring(L, target.data(), target.size());
        lua_setfield(L, -2, "target");
        lua_rawseti(L, -2, static_cast<int>(i + 1));
    }
    return 1;
}

// mep.ctest_parse_line(line) -> {kind = 'start', name} | {kind = 'result',
// name, status, detail, seconds} | nil: see meptest::ParseCtestLine.
/**
 * @brief Implements mep.ctest_parse_line(line): classifies one line of a live ctest run.
 * @param L Lua state; arg 1 is one output line.
 * @return Number of values pushed (1: a start/result table, or nil for any other line).
 */
int l_ctest_parse_line(lua_State *L) {
    size_t len = 0;
    const char *s = luaL_checklstring(L, 1, &len);
    meptest::CtestLine line = meptest::ParseCtestLine(std::string(s, len));
    if (line.kind == meptest::CtestLine::Kind::Other) {
        lua_pushnil(L);
        return 1;
    }
    PushCtestResult(L, line.result);
    lua_pushstring(L, line.kind == meptest::CtestLine::Kind::Start ? "start" : "result");
    lua_setfield(L, -2, "kind");
    return 1;
}

// mep.ctest_parse_output(lines) -> array of {name, status, detail, seconds,
// output}: see meptest::ParseCtestOutput.
/**
 * @brief Implements mep.ctest_parse_output(lines): every test result in a ctest run, with its output.
 * @param L Lua state; arg 1 is an array of the run's output lines.
 * @return Number of values pushed (1: array of result tables, in run order).
 */
int l_ctest_parse_output(lua_State *L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    std::vector<std::string> lines;
    lua_Integer n = static_cast<lua_Integer>(lua_rawlen(L, 1));
    for (lua_Integer i = 1; i <= n; i++) {
        lua_rawgeti(L, 1, i);
        lines.emplace_back(lua_isstring(L, -1) ? lua_tostring(L, -1) : "");
        lua_pop(L, 1);
    }
    std::vector<meptest::CtestResult> results = meptest::ParseCtestOutput(lines);
    lua_createtable(L, static_cast<int>(results.size()), 0);
    for (size_t i = 0; i < results.size(); i++) {
        PushCtestResult(L, results[i]);
        lua_rawseti(L, -2, static_cast<int>(i + 1));
    }
    return 1;
}

// mep.ctest_name_regex(name) -> '^name$' with regex metacharacters escaped:
// see meptest::CtestExactNameRegex.
/**
 * @brief Implements mep.ctest_name_regex(name): an anchored ctest -R pattern matching exactly one test.
 * @param L Lua state; arg 1 is the test name.
 * @return Number of values pushed (1: the regex string).
 */
int l_ctest_name_regex(lua_State *L) {
    size_t len = 0;
    const char *s = luaL_checklstring(L, 1, &len);
    std::string re = meptest::CtestExactNameRegex(std::string(s, len));
    lua_pushlstring(L, re.data(), re.size());
    return 1;
}

// mep.test_protocol_parse_line(line) -> {kind = 'runner', runner} |
// {kind = 'case' | 'start', name} | {kind = 'result', name, status, detail,
// seconds} | nil: one line of a test driver's output, see
// meptest::ParseProtocolLine.
/**
 * @brief Implements mep.test_protocol_parse_line(line): classifies one line of a test driver's output.
 * @param L Lua state; arg 1 is one output line.
 * @return Number of values pushed (1: a runner/case/start/result table, or nil for any other line).
 */
int l_test_protocol_parse_line(lua_State *L) {
    size_t len = 0;
    const char *s = luaL_checklstring(L, 1, &len);
    meptest::ProtocolLine line = meptest::ParseProtocolLine(std::string(s, len));
    using K = meptest::ProtocolLine::Kind;
    if (line.kind == K::Other) {
        lua_pushnil(L);
        return 1;
    }
    if (line.kind == K::Runner) {
        lua_createtable(L, 0, 2);
        lua_pushlstring(L, line.runner.data(), line.runner.size());
        lua_setfield(L, -2, "runner");
    } else {
        PushCtestResult(L, line.result);
    }
    lua_pushstring(L, line.kind == K::Runner ? "runner" : line.kind == K::Case ? "case" : line.kind == K::Start ? "start" : "result");
    lua_setfield(L, -2, "kind");
    return 1;
}

// mep.test_protocol_cases(lines) -> array of test names: what a driver's
// listing run reported, see meptest::ParseProtocolCases.
/**
 * @brief Implements mep.test_protocol_cases(lines): the test names a driver's listing reported.
 * @param L Lua state; arg 1 is an array of the listing's output lines.
 * @return Number of values pushed (1: array of names, in order, each once).
 */
int l_test_protocol_cases(lua_State *L) {
    PushCtestStrings(L, meptest::ParseProtocolCases(CheckLuaLines(L, 1)));
    return 1;
}

// mep.test_protocol_parse_output(lines) -> array of {name, status, detail,
// seconds, output}: every result in a driver's run, see
// meptest::ParseProtocolOutput.
/**
 * @brief Implements mep.test_protocol_parse_output(lines): every test result in a driver's run, with its output.
 * @param L Lua state; arg 1 is an array of the run's output lines.
 * @return Number of values pushed (1: array of result tables, in run order).
 */
int l_test_protocol_parse_output(lua_State *L) {
    std::vector<meptest::CtestResult> results = meptest::ParseProtocolOutput(CheckLuaLines(L, 1));
    lua_createtable(L, static_cast<int>(results.size()), 0);
    for (size_t i = 0; i < results.size(); i++) {
        PushCtestResult(L, results[i]);
        lua_rawseti(L, -2, static_cast<int>(i + 1));
    }
    return 1;
}

// mep.test_driver_path(name) -> path | nil, err: one of the Tests panel's
// drivers (assets/test_drivers, embedded at build time by CMakeLists.txt),
// written under MepDataDir()/test-drivers so a runner can be pointed at a
// file. Rewritten whenever its text differs, so a new mep never runs an
// old driver.
/**
 * @brief Implements mep.test_driver_path(name): the on-disk path of an embedded test driver, writing it out if needed.
 * @param L Lua state; arg 1 is the driver's file name (e.g. "python_driver.py").
 * @return Number of values pushed (1: the path, or 2: nil and an error message).
 */
int l_test_driver_path(lua_State *L) {
    const std::string name = luaL_checkstring(L, 1);
    const char *text = nullptr;
    for (const MepTestDriver &d : kMepTestDrivers)
        if (name == d.name) text = d.text;
    if (!text) {
        lua_pushnil(L);
        lua_pushstring(L, ("no test driver named " + name).c_str());
        return 2;
    }
    const std::string base = MepDataDir();
    if (base.empty()) {
        lua_pushnil(L);
        lua_pushstring(L, "no data directory to write the test driver to");
        return 2;
    }
    const std::filesystem::path dir = std::filesystem::path(base) / "test-drivers";
    const std::filesystem::path path = dir / name;
    std::string current;
    {
        std::ifstream in(path, std::ios::binary);
        if (in) current.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    }
    if (current != text) {
        std::error_code ec;
        std::filesystem::create_directories(dir, ec);
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        out << text;
        if (!out) {
            lua_pushnil(L);
            lua_pushstring(L, ("could not write " + path.string()).c_str());
            return 2;
        }
    }
    const std::string p = path.string();
    lua_pushlstring(L, p.data(), p.size());
    return 1;
}

// mep.syntax_highlight_fallback(ns, keywords, comment_prefix): the
// no-vendored-grammar fallback lexer over the *current* buffer -- see
// Editor::SyntaxHighlightFallback. `keywords` is a plain array of
// strings; `comment_prefix` may be nil/omitted (no comment highlighting
// for that filetype).
/**
 * @brief Implements mep.syntax_highlight_fallback(ns, keywords, comment_prefix): runs the no-vendored-grammar fallback lexer over the current buffer.
 * @param L Lua state; arg 1 is the namespace id, arg 2 an array of keyword strings, optional arg 3 a comment prefix string.
 * @return Number of values pushed (0).
 */
int l_syntax_highlight_fallback(lua_State *L) {
    int ns = static_cast<int>(luaL_checkinteger(L, 1));
    luaL_checktype(L, 2, LUA_TTABLE);
    std::vector<std::string> keywords;
    lua_Integer n = static_cast<lua_Integer>(lua_rawlen(L, 2));
    for (lua_Integer i = 1; i <= n; i++) {
        lua_rawgeti(L, 2, i);
        if (lua_isstring(L, -1)) keywords.emplace_back(lua_tostring(L, -1));
        lua_pop(L, 1);
    }
    std::string comment_prefix = (lua_gettop(L) >= 3 && lua_isstring(L, 3)) ? lua_tostring(L, 3) : "";
    GetEditor(L)->SyntaxHighlightFallback(ns, keywords, comment_prefix);
    return 0;
}

// mep.csv_highlight(ns): per-column colours over the current .csv buffer
// -- see Editor::SyntaxHighlightCsv.
int l_csv_highlight(lua_State *L) {
    GetEditor(L)->SyntaxHighlightCsv(static_cast<int>(luaL_checkinteger(L, 1)));
    return 0;
}

// mep.org_highlight_emphasis(ns): org emphasis markup over the *current*
// buffer -- see Editor::OrgHighlightEmphasis.
/**
 * @brief Implements mep.org_highlight_emphasis(ns): highlights org emphasis markup over the current buffer.
 * @param L Lua state; arg 1 is the namespace id.
 * @return Number of values pushed (0).
 */
int l_org_highlight_emphasis(lua_State *L) {
    int ns = static_cast<int>(luaL_checkinteger(L, 1));
    GetEditor(L)->OrgHighlightEmphasis(ns);
    return 0;
}

// mep.org_link_scan(ns): rebuilds the current buffer's org link registry
// and emits its conceal/underline decorations into `ns` -- see
// Editor::OrgLinkScan. The registry half is what makes links clickable
// (DrawPane, main.cpp), so this runs whether or not concealment is on.
/**
 * @brief Implements mep.org_link_scan(ns): rescans the current org buffer's links.
 * @param L Lua state; arg 1 is the namespace id.
 * @return Number of values pushed (0).
 */
int l_org_link_scan(lua_State *L) {
    int ns = static_cast<int>(luaL_checkinteger(L, 1));
    GetEditor(L)->OrgLinkScan(ns);
    return 0;
}

// mep.org_rescan_rows(link_ns, emphasis_ns, row, ...) -> true, or false when
// a full rescan is needed: re-renders the Org links and emphasis of just
// the given rows (1-indexed) -- what a cursor move changes, since only the
// cursor's row is shown unconcealed. Rescanning all of a 20k-line file on
// every cursor move was most of an Org frame (plans/PERFORMANCE_PLAN.md
// Phase 3). False when the text changed since the last full scans.
int l_org_rescan_rows(lua_State *L) {
    const int link_ns = static_cast<int>(luaL_checkinteger(L, 1));
    const int emphasis_ns = static_cast<int>(luaL_checkinteger(L, 2));
    std::vector<int> rows;
    for (int i = 3; i <= lua_gettop(L); i++)
        if (lua_isinteger(L, i)) rows.push_back(static_cast<int>(lua_tointeger(L, i)) - 1);
    Editor *ed = GetEditor(L);
    const bool ok = ed->OrgLinkScan(link_ns, &rows) && ed->OrgHighlightEmphasis(emphasis_ns, &rows);
    lua_pushboolean(L, ok ? 1 : 0);
    return 1;
}

// --- mepml (src/mepml_doc.h, Editor::Mepml*; driven by kBuiltinMepml) ---

/**
 * @brief Implements mep.mepml_scan(ns [, own_diagnostics]): re-parses the current mepml buffer and emits its decorations into `ns`.
 * @param L Lua state; arg 1 is the namespace id, optional arg 2 false to leave diagnostics to a language server.
 * @return Number of values pushed (0).
 */
int l_mepml_scan(lua_State *L) {
    const bool own = lua_isnoneornil(L, 2) || lua_toboolean(L, 2) != 0;
    GetEditor(L)->MepmlScan(static_cast<int>(luaL_checkinteger(L, 1)), own);
    return 0;
}

/**
 * @brief Implements mep.mepml_folds(): rebuilds the current mepml buffer's heading/block folds.
 * @param L Lua state.
 * @return Number of values pushed (0).
 */
/**
 * @brief Implements mep.mepml_video_toggle(): plays or pauses the video drawn at (or near) the cursor.
 * @param L Lua state.
 * @return Number of values pushed (1: whether a video was there to toggle).
 */
int l_mepml_video_toggle(lua_State *L) {
    lua_pushboolean(L, GetEditor(L)->MepmlVideoToggleAtCursor() ? 1 : 0);
    return 1;
}

int l_mepml_folds(lua_State *L) {
    GetEditor(L)->RecomputeMepmlFolds();
    return 0;
}

namespace {
void PushMepmlValue(lua_State *L, const mepml::Value &v) {
    switch (v.kind) {
        case mepml::ValueKind::Int: lua_pushinteger(L, static_cast<lua_Integer>(v.i)); break;
        case mepml::ValueKind::Double: lua_pushnumber(L, v.d); break;
        case mepml::ValueKind::String: lua_pushlstring(L, v.s.data(), v.s.size()); break;
    }
}
}  // namespace

// mep.mepml_block_at(row) -> the code block covering 1-based `row` (its
// //? option lines, fences, body or results region), or nil:
//   { lang, code, fence_row (1-based), options = {name = value, ...},
//     option_list = {{name=, value=}, ...}, include = path }
// `code` is what runs: the lines between the fences -- for a block with
// include= (and `include` that file's resolved path) the file's, which
// fill empty fences. Pass true as arg 2 for the runner's resolved source and key.
/**
 * @brief Implements mep.mepml_block_at(row): describes the mepml code block at a 1-based row.
 * @param L Lua state; arg 1 is the 1-based row.
 * @return Number of values pushed (1: the table, or nil).
 */
int l_mepml_block_at(lua_State *L) {
    const int row = static_cast<int>(luaL_checkinteger(L, 1)) - 1;
    // (With the files it reads: a block's `include=` code is the file's.)
    const mepml::Document &doc = GetEditor(L)->MepmlParseCurrent(true);
    for (const mepml::Block &b : doc.blocks) {
        if (!b.origin.empty() || b.kind != mepml::BlockKind::Code || row < b.line_start || row > b.line_end) continue;
        const bool for_run = lua_toboolean(L, 2);
        lua_newtable(L);
        lua_pushlstring(L, b.lang.data(), b.lang.size());
        lua_setfield(L, -2, "lang");
        lua_pushlstring(L, b.code.data(), b.code.size());
        lua_setfield(L, -2, "code");
        lua_pushinteger(L, b.code_line_start);  // fence row, 1-based
        lua_setfield(L, -2, "fence_row");
        if (!b.include.empty()) {
            lua_pushlstring(L, b.include.data(), b.include.size());
            lua_setfield(L, -2, "include");
        }
        lua_newtable(L);
        for (const mepml::Option &o : b.options) {
            PushMepmlValue(L, o.value);
            lua_setfield(L, -2, o.name.c_str());
        }
        lua_setfield(L, -2, "options");
        lua_newtable(L);
        lua_Integer k = 1;
        for (const mepml::Option &o : b.options) {
            lua_newtable(L);
            lua_pushlstring(L, o.name.data(), o.name.size());
            lua_setfield(L, -2, "name");
            lua_pushlstring(L, o.value.s.data(), o.value.s.size());
            lua_setfield(L, -2, "value");
            lua_rawseti(L, -2, k++);
        }
        lua_setfield(L, -2, "option_list");
        if (for_run && (mepml::FindCodeOption(b, "use") || mepml::FindCodeOption(b, "id") ||
                        mepml::FindCodeOption(b, "cache"))) {
            const mepml::CodeRunSource run = mepml::ResolveCodeRunSource(doc, b);
            lua_pushlstring(L, run.code.data(), run.code.size());
            lua_setfield(L, -2, "run_code");
            lua_pushlstring(L, run.key.data(), run.key.size());
            lua_setfield(L, -2, "run_key");
            if (!run.error.empty()) {
                lua_pushlstring(L, run.error.data(), run.error.size());
                lua_setfield(L, -2, "run_error");
            }
            if (const mepml::Option *id = mepml::FindCodeOption(b, "id")) {
                lua_pushlstring(L, id->value.s.data(), id->value.s.size());
                lua_setfield(L, -2, "id");
            }
        }
        return 1;
    }
    lua_pushnil(L);
    return 1;
}

// mep.mepml_code_blocks() -> {{lang=, first=, last=, included=}, ...}: every
// code block's body rows (1-based, inclusive), for embedded-language
// highlighting and for running them all. A block whose code is a file's
// (include=) has included = true and no body rows (first > last).
/**
 * @brief Implements mep.mepml_code_blocks(): lists the current mepml buffer's code-block bodies.
 * @param L Lua state.
 * @return Number of values pushed (1: the array).
 */
int l_mepml_code_blocks(lua_State *L) {
    const mepml::Document &doc = GetEditor(L)->MepmlParseCurrent(true);
    lua_newtable(L);
    lua_Integer k = 1;
    for (const mepml::Block &b : doc.blocks) {
        if (!b.origin.empty() || b.kind != mepml::BlockKind::Code) continue;
        // An empty fence can still run source supplied by include= or use=.
        if (b.code_line_end < b.code_line_start && b.include.empty() && !mepml::FindCodeOption(b, "use")) continue;
        lua_newtable(L);
        lua_pushlstring(L, b.lang.data(), b.lang.size());
        lua_setfield(L, -2, "lang");
        lua_pushinteger(L, b.code_line_start + 1);
        lua_setfield(L, -2, "first");
        lua_pushinteger(L, b.code_line_end + 1);
        lua_setfield(L, -2, "last");
        if (!b.include.empty()) {
            lua_pushboolean(L, 1);
            lua_setfield(L, -2, "included");
        }
        lua_rawseti(L, -2, k++);
    }
    return 1;
}

// mep.mepml_parse_ready() -> whether the current buffer's mepml parse can be
// had without parsing on this thread (Editor::MepmlParseReady); asking
// starts a background parse when a large buffer's is stale. True for any
// buffer that is not mepml.
/**
 * @brief Implements mep.mepml_parse_ready(): whether the current mepml buffer's parse is ready.
 * @param L Lua state.
 * @return Number of values pushed (1: boolean).
 */
int l_mepml_parse_ready(lua_State *L) {
    lua_pushboolean(L, GetEditor(L)->MepmlParseReady());
    return 1;
}
/**
 * @brief Implements mep.mepml_tables_stale(): whether a table's inline maths rendered at another width than it was laid out for.
 * @param L Lua state.
 * @return Number of values pushed (1: the flag).
 */
int l_mepml_tables_stale(lua_State *L) {
    lua_pushboolean(L, GetEditor(L)->MepmlTablesStale());
    return 1;
}

// mep.mepml_ts_code_blocks(text) -> the same shape as mep.mepml_code_blocks,
// read off the grammar's tree for `text` (TreesitterMepmlCodeBlocks) -- for
// the syntax pass, which has just parsed that tree and would otherwise
// run a whole mepml::Parse after every edit only to find the blocks.
/**
 * @brief Implements mep.mepml_ts_code_blocks(text): the code-block bodies of a mepml text, from its tree-sitter tree.
 * @param L Lua state; arg 1 the mepml text.
 * @return Number of values pushed (1: an array of {lang=, first=, last=}, rows 1-based inclusive).
 */
int l_mepml_ts_code_blocks(lua_State *L) {
    size_t len = 0;
    const char *text = luaL_checklstring(L, 1, &len);
    const std::vector<TSCodeBlockRange> blocks = TreesitterMepmlCodeBlocks(std::string(text, len));
    lua_createtable(L, static_cast<int>(blocks.size()), 0);
    lua_Integer k = 1;
    for (const TSCodeBlockRange &b : blocks) {
        lua_createtable(L, 0, 3);
        lua_pushlstring(L, b.lang.data(), b.lang.size());
        lua_setfield(L, -2, "lang");
        lua_pushinteger(L, b.first_row + 1);
        lua_setfield(L, -2, "first");
        lua_pushinteger(L, b.last_row + 1);
        lua_setfield(L, -2, "last");
        lua_rawseti(L, -2, k++);
    }
    return 1;
}

/**
 * @brief Implements mep.rmd_chunks(lines): the knitr chunks of an R Markdown text (ScanRmdChunks).
 * @param L Lua state; arg 1 an array of line strings.
 * @return Number of values pushed (1: an array of {engine=, label=, eval=, header=, first=, last=, close=} with
 * 1-based rows: header the ```{...} line, first..last the body (last < first when empty), close the closing fence).
 */
int l_rmd_chunks(lua_State *L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    std::vector<std::string> lines;
    const lua_Integer n = luaL_len(L, 1);
    lines.reserve(static_cast<size_t>(n));
    for (lua_Integer i = 1; i <= n; i++) {
        lua_rawgeti(L, 1, i);
        size_t len = 0;
        const char *line = lua_tolstring(L, -1, &len);
        lines.emplace_back(line ? std::string(line, len) : std::string());
        lua_pop(L, 1);
    }
    lua_newtable(L);
    lua_Integer k = 1;
    for (const NotebookCellSpan &sp : ScanRmdChunks(lines)) {
        if (sp.type != NotebookCellType::Code) continue;
        lua_createtable(L, 0, 7);
        lua_pushstring(L, sp.engine.c_str());
        lua_setfield(L, -2, "engine");
        lua_pushstring(L, sp.label.c_str());
        lua_setfield(L, -2, "label");
        lua_pushboolean(L, sp.eval);
        lua_setfield(L, -2, "eval");
        lua_pushinteger(L, sp.marker_row + 1);
        lua_setfield(L, -2, "header");
        lua_pushinteger(L, sp.first_row + 1);
        lua_setfield(L, -2, "first");
        lua_pushinteger(L, sp.end_row);
        lua_setfield(L, -2, "last");
        lua_pushinteger(L, sp.close_row + 1);
        lua_setfield(L, -2, "close");
        lua_rawseti(L, -2, k++);
    }
    return 1;
}

// mep.mepml_outline() -> {{level=, title=, row=}, ...} (row 1-based).
/**
 * @brief Implements mep.mepml_outline(): lists the current mepml buffer's headings.
 * @param L Lua state.
 * @return Number of values pushed (1: the array).
 */
int l_mepml_outline(lua_State *L) {
    const mepml::Document &doc = GetEditor(L)->MepmlParseCurrent(false);
    lua_newtable(L);
    lua_Integer k = 1;
    for (const mepml::Block &b : doc.blocks) {
        if (b.kind != mepml::BlockKind::Heading) continue;
        std::string title = b.text.substr(static_cast<size_t>(mepml::LineHeadingMarkupLen(b.text)));
        lua_newtable(L);
        lua_pushinteger(L, b.level);
        lua_setfield(L, -2, "level");
        lua_pushlstring(L, title.data(), title.size());
        lua_setfield(L, -2, "title");
        lua_pushinteger(L, b.line_start + 1);
        lua_setfield(L, -2, "row");
        lua_rawseti(L, -2, k++);
    }
    return 1;
}

// mep.mepml_splice_results(buffer_id, fence_row, code, output) -> bool:
// writes `output` as the results region of the block whose ``` line is
// 1-based `fence_row` in that buffer, refusing if the body has changed.
/**
 * @brief Implements mep.mepml_splice_results(buffer_id, fence_row, code, output).
 * @param L Lua state; buffer id, 1-based fence row, the block's code, the output text.
 * @return Number of values pushed (1: whether the results were written).
 */
int l_mepml_splice_results(lua_State *L) {
    const int buffer_id = static_cast<int>(luaL_checkinteger(L, 1));
    const int fence_row = static_cast<int>(luaL_checkinteger(L, 2)) - 1;
    size_t code_len, output_len, key_len;
    const char *code = luaL_checklstring(L, 3, &code_len);
    const char *output = luaL_optlstring(L, 4, "", &output_len);
    const char *key = luaL_optlstring(L, 5, "", &key_len);
    lua_pushboolean(L, GetEditor(L)->MepmlSpliceResults(buffer_id, fence_row, {code, code_len},
                                                        {output, output_len}, {key, key_len}));
    return 1;
}

// mep.mepml_run_cache(document, id, key [, output]) -> cached output or nil
// on lookup; true/false on store. Each block has one replaceable entry.
int l_mepml_run_cache(lua_State *L) {
    const bool store = !lua_isnoneornil(L, 4);
#if defined(__linux__) || defined(__APPLE__)
    const std::string document = luaL_checkstring(L, 1);
    size_t id_size, key_size;
    const char *id_text = luaL_checklstring(L, 2, &id_size);
    const std::string id(id_text, id_size);
    const char *key_text = luaL_checklstring(L, 3, &key_size);
    const std::string key_header = std::to_string(key_size) + "\n";
    std::error_code ec;
    const auto source = std::filesystem::absolute(document, ec);
    if (!ec && std::filesystem::is_regular_file(source, ec) && mepml::ValidCodeId(id)) {
        const std::filesystem::path dir = source.lexically_normal().string() + ".mep-cache";
        const auto path = dir / ("block-" + id);
        if (!store && std::filesystem::is_regular_file(path, ec)) {
            std::ifstream in(path, std::ios::binary);
            std::string key(key_size, '\0');
            std::string length;
            if (std::getline(in, length) && length + '\n' == key_header &&
                in.read(key.data(), static_cast<std::streamsize>(key.size())) &&
                key.compare(0, key.size(), key_text, key_size) == 0 && std::getline(in, length)) {
                const std::string output{std::istreambuf_iterator<char>(in), {}};
                if (length == std::to_string(output.size())) {
                    lua_pushlstring(L, output.data(), output.size());
                    return 1;
                }
            }
        }
        if (store) {
            size_t output_size;
            const char *output = luaL_checklstring(L, 4, &output_size);
            std::filesystem::create_directory(dir, ec);
            if (!ec) {
                std::string tmp = path.string() + ".XXXXXX";
                const int fd = mkstemp(tmp.data());
                if (fd >= 0) {
                    bool ok = false;
                    if (FILE *file = fdopen(fd, "wb")) {
                        const std::string output_header = std::to_string(output_size) + "\n";
                        ok = std::fwrite(key_header.data(), 1, key_header.size(), file) == key_header.size() &&
                             std::fwrite(key_text, 1, key_size, file) == key_size &&
                             std::fwrite(output_header.data(), 1, output_header.size(), file) == output_header.size() &&
                             std::fwrite(output, 1, output_size, file) == output_size;
                        ok = (std::fclose(file) == 0) && ok;
                    } else {
                        close(fd);
                    }
                    if (ok) std::filesystem::rename(tmp, path, ec);
                    if (!ok || ec) std::filesystem::remove(tmp, ec);
                    else {
                        lua_pushboolean(L, true);
                        return 1;
                    }
                }
            }
        }
    }
#endif
    if (store) lua_pushboolean(L, false);
    else lua_pushnil(L);
    return 1;
}

// mep.mepml_terminal_start(buffer_id, fence_row [, argv [, temp_files]])
// -> run id | nil: runs the block whose ``` fence is on 1-based `fence_row`
// in a terminal inside its results (Editor::MepmlTerminalStart). `argv`
// (results=exec) is the program to run in place of the block's command;
// `temp_files` are deleted once it is done.
/**
 * @brief Implements mep.mepml_terminal_start(buffer_id, fence_row [, argv [, temp_files]]): runs a block's program in a terminal inside its results.
 * @param L Lua state; the buffer id, the 1-based fence row, optionally the argv table and the temp-file table.
 * @return Number of values pushed (1: the run id, or nil).
 */
int l_mepml_terminal_start(lua_State *L) {
    auto strings_at = [L](int idx) {
        std::vector<std::string> out;
        if (!lua_istable(L, idx)) return out;
        const lua_Integer n = static_cast<lua_Integer>(lua_rawlen(L, idx));
        for (lua_Integer k = 1; k <= n; ++k) {
            lua_rawgeti(L, idx, k);
            if (lua_isstring(L, -1)) out.emplace_back(lua_tostring(L, -1));
            lua_pop(L, 1);
        }
        return out;
    };
    const bool has_argv = lua_istable(L, 3);
    const std::vector<std::string> argv = strings_at(3);
    const std::vector<std::string> temps = strings_at(4);
    const int id = GetEditor(L)->MepmlTerminalStart(static_cast<int>(luaL_checkinteger(L, 1)),
                                                    static_cast<int>(luaL_checkinteger(L, 2)) - 1,
                                                    has_argv ? &argv : nullptr, temps, luaL_optnumber(L, 5, 0.0));
    if (id < 0) lua_pushnil(L);
    else lua_pushinteger(L, id);
    return 1;
}

// mep.mepml_gui_start(buffer_id, fence_row [, argv [, temp_files]]) -> run
// id | nil: runs the block whose ``` fence is on 1-based `fence_row` as a
// program whose own window is shown inside its results
// (Editor::MepmlGuiStart). `argv` (results=exec-gui) is the program
// babel prepared, in place of the block's command line; `temp_files` are
// deleted once it is done.
/**
 * @brief Implements mep.mepml_gui_start(buffer_id, fence_row [, argv [, temp_files]]): shows a block's program window inside its results.
 * @param L Lua state; the buffer id, the 1-based fence row, optionally the argv table and the temp-file table.
 * @return Number of values pushed (1: the run id, or nil).
 */
int l_mepml_gui_start(lua_State *L) {
    auto strings_at = [L](int idx) {
        std::vector<std::string> out;
        if (!lua_istable(L, idx)) return out;
        const lua_Integer n = static_cast<lua_Integer>(lua_rawlen(L, idx));
        for (lua_Integer k = 1; k <= n; ++k) {
            lua_rawgeti(L, idx, k);
            if (lua_isstring(L, -1)) out.emplace_back(lua_tostring(L, -1));
            lua_pop(L, 1);
        }
        return out;
    };
    const bool has_argv = lua_istable(L, 3);
    const std::vector<std::string> argv = strings_at(3);
    const std::vector<std::string> temps = strings_at(4);
    const int id = GetEditor(L)->MepmlGuiStart(static_cast<int>(luaL_checkinteger(L, 1)),
                                               static_cast<int>(luaL_checkinteger(L, 2)) - 1, has_argv ? &argv : nullptr, temps,
                                               luaL_optnumber(L, 5, 0.0));
    if (id < 0) lua_pushnil(L);
    else lua_pushinteger(L, id);
    return 1;
}

// mep.mepml_web_start(buffer_id, fence_row, url [, server_argv [, temp_files]])
// -> run id | nil: shows a results=web block's page in mep's own web view
// inside its results (Editor::MepmlWebStart): `url` when it is not "",
// else the first http(s) address `server_argv` -- the web app babel
// prepared, stopped with the run -- prints.
/**
 * @brief Implements mep.mepml_web_start(buffer_id, fence_row, url [, server_argv [, temp_files]]): a web page in a block's results.
 * @param L Lua state; the buffer id, the 1-based fence row, the URL ("" to wait for the server's), the server argv, the temp files.
 * @return Number of values pushed (1: the run id, or nil).
 */
int l_mepml_web_start(lua_State *L) {
    auto strings_at = [L](int idx) {
        std::vector<std::string> out;
        if (!lua_istable(L, idx)) return out;
        const lua_Integer n = static_cast<lua_Integer>(lua_rawlen(L, idx));
        for (lua_Integer k = 1; k <= n; ++k) {
            lua_rawgeti(L, idx, k);
            if (lua_isstring(L, -1)) out.emplace_back(lua_tostring(L, -1));
            lua_pop(L, 1);
        }
        return out;
    };
    const std::string url = luaL_optstring(L, 3, "");
    const std::vector<std::string> server = strings_at(4);
    const std::vector<std::string> temps = strings_at(5);
    const int id = GetEditor(L)->MepmlWebStart(static_cast<int>(luaL_checkinteger(L, 1)),
                                               static_cast<int>(luaL_checkinteger(L, 2)) - 1, url, server, temps,
                                               luaL_optnumber(L, 6, 0.0));
    if (id < 0) lua_pushnil(L);
    else lua_pushinteger(L, id);
    return 1;
}

// mep.mepml_terminal_stop() -> bool: stops the block running under the cursor.
/**
 * @brief Implements mep.mepml_terminal_stop(): stops the mepml block running under the cursor.
 * @param L Lua state.
 * @return Number of values pushed (1: whether a running block was found).
 */
int l_mepml_terminal_stop(lua_State *L) {
    Editor *ed = GetEditor(L);
    int row = 0, col = 0;
    ed->GetCursorForLua(&row, &col);
    const int run = ed->MepmlTerminalRunAt(row);
    lua_pushboolean(L, run >= 0 && ed->MepmlTerminalStop(run));
    return 1;
}

// mep.mepml_terminal_focus() -> bool: gives the keyboard to the terminal
// of the block running under the cursor.
/**
 * @brief Implements mep.mepml_terminal_focus(): sends the keyboard to the terminal of the block under the cursor.
 * @param L Lua state.
 * @return Number of values pushed (1: whether a running block was found).
 */
int l_mepml_terminal_focus(lua_State *L) {
    Editor *ed = GetEditor(L);
    int row = 0, col = 0;
    ed->GetCursorForLua(&row, &col);
    lua_pushboolean(L, ed->MepmlTerminalFocus(ed->MepmlTerminalRunAt(row)));
    return 1;
}

// mep.mepml_link_at(row, col) -> the link target under 1-based (row, col), or nil.
/**
 * @brief Implements mep.mepml_link_at(row, col): the target of the mepml link at a 1-based position.
 * @param L Lua state; 1-based row and column.
 * @return Number of values pushed (1: the target string, or nil).
 */
int l_mepml_link_at(lua_State *L) {
    const int row = static_cast<int>(luaL_checkinteger(L, 1)) - 1;
    const int col = static_cast<int>(luaL_checkinteger(L, 2)) - 1;
    Editor *ed = GetEditor(L);
    if (const std::vector<Buffer::OrgLinkSpan> *spans = ed->OrgLinkSpansForRow(ed->CurrentBufferId(), row)) {
        for (const Buffer::OrgLinkSpan &sp : *spans) {
            if (col >= sp.col_start && col < sp.col_end) {
                lua_pushlstring(L, sp.target.data(), sp.target.size());
                return 1;
            }
        }
    }
    lua_pushnil(L);
    return 1;
}

// mep.mepml_export_html(path) -> true | nil, err: exports the current
// buffer (imports expanded) as a standalone HTML page.
// The export options for the buffer's document: the generated-file notice
// names the .mepml it came from.
mepml::ExportOptions MepmlExportOptions(Editor *ed) {
    mepml::ExportOptions opts;
    const std::string file = ed->MepmlCurrentFile();
    if (!file.empty()) opts.source = std::filesystem::path(file).filename().string();
    return opts;
}

/**
 * @brief Implements mep.mepml_export_html(path): writes the current mepml buffer as standalone HTML.
 * @param L Lua state; arg 1 is the output path.
 * @return Number of values pushed (1 on success: true; 2 on failure: nil, message).
 */
int l_mepml_export_html(lua_State *L) {
    const std::string path = luaL_checkstring(L, 1);
    Editor *ed = GetEditor(L);
    const mepml::Document doc =
        ed->MepmlParseForExport(mepml::ExportTags(mepml::Format::Html, ed->MepmlParseCurrent(false)));
    const std::string file = ed->MepmlCurrentFile();
    const std::string base = file.empty() ? std::string(".") : std::filesystem::path(file).parent_path().string();
    const std::string html = mepml::WithGeneratedNotice(mepml::Format::Html, doc, MepmlExportOptions(ed),
                                                        mepml::ToHtmlFor(doc, path, base));  // a presentation is a slideshow
    std::string err;
    std::ofstream f(mepml::EnsureExportDir(path, &err) ? path : std::string(), std::ios::binary);
    if (!f) {
        lua_pushnil(L);
        lua_pushstring(L, (err.empty() ? "cannot write " + path : err).c_str());
        return 2;
    }
    f << html;
    lua_pushboolean(L, 1);
    return 1;
}

// mep.mepml_export(path [, 'beamer'] [, 'pdf'] [, 'no-notice']) -> true | nil, err:
// exports the current buffer (imports expanded) to the format `path`'s
// extension names -- html, md, org, rtf, docx, odt, tex, txt, pptx or odp
// (mepml_convert.h); a presentation's html and tex are its slideshow and
// Beamer deck. Images resolve against the buffer's own directory. PDF is
// the .tex compiled by the caller (kBuiltinMepml runs mep.tex_compile without
// blocking the editor). With 'beamer', `path` is a .tex and gets the
// Beamer deck whatever the Type; a further 'pdf' says the .tex is on its
// way to a PDF (so \when(pdf, ...) matches). The text exports start with a
// comment saying the file was generated from the .mepml and is not the one
// to edit; 'no-notice' leaves it out, as does `//? Notice: no` in the
// document.
/**
 * @brief Implements mep.mepml_export(path [, 'beamer'] [, 'pdf'] [, 'no-notice']): writes the current mepml buffer in the format named by the path's extension.
 * @param L Lua state; arg 1 is the output path.
 * @return Number of values pushed (1 on success: true; 2 on failure: nil, message).
 */
int l_mepml_export(lua_State *L) {
    const std::string path = luaL_checkstring(L, 1);
    bool beamer = false, pdf = false, notice = true;
    for (int i = 2; i <= lua_gettop(L); ++i) {
        if (!lua_isstring(L, i)) continue;
        const std::string flag = lua_tostring(L, i);
        if (flag == "beamer") beamer = true;
        else if (flag == "pdf") pdf = true;
        else if (flag == "no-notice") notice = false;
    }
    const mepml::Format format = mepml::FormatFromPath(path);
    // What the export is, for \when / \raw.
    auto tags = [&](Editor *e) {
        return mepml::ExportTags(pdf && format == mepml::Format::Latex ? mepml::Format::Pdf : format,
                                 e->MepmlParseCurrent(false), beamer);
    };
    std::string err;
    if (beamer && format != mepml::Format::Latex) {
        err = "a Beamer export is written as .tex, not " + path;
    } else if (!mepml::EnsureExportDir(path, &err)) {
        // (the build directory: `err` says why it could not be made)
    } else if (beamer) {
        Editor *ed = GetEditor(L);
        const std::string file = ed->MepmlCurrentFile();
        const std::string base = file.empty() ? std::string(".") : std::filesystem::path(file).parent_path().string();
        mepml::ExportOptions opts = MepmlExportOptions(ed);
        opts.notice = notice;
        const mepml::Document doc = ed->MepmlParseForExport(tags(ed));
        const std::string tex = mepml::ToBeamer(doc, base, &err);
        if (!tex.empty()) {
            std::ofstream out(path, std::ios::binary);
            if (out << mepml::WithGeneratedNotice(mepml::Format::Latex, doc, opts, tex)) {
                lua_pushboolean(L, 1);
                return 1;
            }
            err = "cannot write " + path;
        }
    } else if (format == mepml::Format::Mepml || !mepml::CanExport(format) || format == mepml::Format::Pdf) {
        err = "cannot export to " + path + " (html, md, org, rtf, docx, odt, tex, txt, pptx, odp)";
    } else {
        Editor *ed = GetEditor(L);
        const std::string file = ed->MepmlCurrentFile();
        const std::string base = file.empty() ? std::string(".") : std::filesystem::path(file).parent_path().string();
        mepml::ExportOptions opts = MepmlExportOptions(ed);
        opts.notice = notice;
        if (mepml::ExportFile(ed->MepmlParseForExport(tags(ed)), path, base, &err, opts)) {
            lua_pushboolean(L, 1);
            return 1;
        }
    }
    lua_pushnil(L);
    lua_pushstring(L, err.c_str());
    return 2;
}

// mep.mepml_export_path(ext) -> path: where an export of the current
// buffer to `ext` (html, pdf, docx ...) goes: `<stem>.<ext>` in the
// document's build directory -- `build` beside it, or what its
// `//? Build:` header names (mepml_convert.h, ExportPath). An untitled
// buffer exports as `untitled.<ext>` under the working directory's.
/**
 * @brief Implements mep.mepml_export_path(ext): the path an export of the current mepml buffer to `ext` is written to, inside the document's build directory (`build` beside it, or its `//? Build:` header's).
 * @param L Lua state; arg 1 is the extension (html, pdf, docx ...).
 * @return Number of values pushed (1: the path).
 */
int l_mepml_export_path(lua_State *L) {
    const std::string ext = luaL_checkstring(L, 1);
    Editor *ed = GetEditor(L);
    lua_pushstring(L, mepml::ExportPath(ed->MepmlParseCurrent(true), ed->MepmlCurrentFile(), ext).c_str());
    return 1;
}

// mep.mepml_post_script(out...) -> script, dir | nil: the current buffer's
// `//? Post:` command as a Bourne-shell script for `sh -c`, with
// MEP_SOURCE, MEP_BUILD and MEP_OUT (the exports `out...`, absolute)
// exported in front, and the directory to run it in (the document's);
// nil when the document has no Post line.
/**
 * @brief Implements mep.mepml_post_script(out...): the current mepml buffer's `//? Post:` command as a shell script (MEP_SOURCE, MEP_BUILD and MEP_OUT exported in front) and the directory to run it in; nil without one.
 * @param L Lua state; args are the export paths just written.
 * @return Number of values pushed (2: script, directory; 1: nil when the document has no Post).
 */
int l_mepml_post_script(lua_State *L) {
    std::vector<std::string> outs;
    for (int i = 1; i <= lua_gettop(L); ++i)
        if (lua_isstring(L, i)) outs.push_back(lua_tostring(L, i));
    Editor *ed = GetEditor(L);
    const std::string file = ed->MepmlCurrentFile();
    const std::string script = mepml::PostShellScript(ed->MepmlParseCurrent(true), file, outs);
    if (script.empty()) {
        lua_pushnil(L);
        return 1;
    }
    std::error_code ec;
    const std::string dir = file.empty() ? std::filesystem::current_path(ec).string()
                                         : std::filesystem::path(file).parent_path().string();
    lua_pushstring(L, script.c_str());
    lua_pushstring(L, dir.c_str());
    return 2;
}

// mep.mepml_import(in_path, out_path) -> out_path | nil, err: converts an
// html/md/org/rtf/docx/odt/txt file to mepml and writes it to out_path
// (pictures inside DOCX/ODT/RTF go to a "<stem>_media" directory beside
// it). Overwrites out_path: the caller asks first.
/**
 * @brief Implements mep.mepml_import(in_path, out_path): converts a document to mepml and writes it.
 * @param L Lua state; arg 1 is the document, arg 2 the .mepml to write.
 * @return Number of values pushed (1 on success: the output path; 2 on failure: nil, message).
 */
int l_mepml_import(lua_State *L) {
    const std::string in = luaL_checkstring(L, 1);
    const std::string out = luaL_checkstring(L, 2);
    std::string text, err;
    if (!mepml::CanImport(mepml::FormatFromPath(in))) {
        err = "cannot import " + in + " (html, md, org, rtf, docx, odt, txt)";
    } else if (mepml::ImportFile(in, out, &text, &err)) {
        std::ofstream f(out, std::ios::binary);
        f << text;
        if (f) {
            lua_pushstring(L, out.c_str());
            return 1;
        }
        err = "cannot write " + out;
    }
    lua_pushnil(L);
    lua_pushstring(L, err.c_str());
    return 2;
}

// mep.mepml_convert_text(text, from, to [, path]) -> text | nil, err:
// converts `text`, a document in the format `from` (mepml, md, org, html,
// rtf), to the text format `to` (md, org, html, txt, tex) by way of mepml:
// the same conversion `mep-mepml convert` and mep.mepml_import do, in
// memory. `path`, the document's file, resolves what it imports and the
// base of its pictures (the current buffer's file when omitted). The
// result carries no generated-file notice: it is not an export of a
// .mepml. The Org export commands' Markdown backend (<leader>oem).
/**
 * @brief Implements mep.mepml_convert_text(text, from, to [, path]): converts a document between text formats through mepml.
 * @param L Lua state; arg 1 is the document text, arg 2 its format, arg 3 the format wanted, arg 4 its file path.
 * @return Number of values pushed (1 on success: the converted text; 2 on failure: nil, message).
 */
int l_mepml_convert_text(lua_State *L) {
    const std::string text = luaL_checkstring(L, 1);
    const mepml::Format from = mepml::FormatFromName(luaL_checkstring(L, 2));
    const mepml::Format to = mepml::FormatFromName(luaL_checkstring(L, 3));
    Editor *ed = GetEditor(L);
    const std::string path = lua_isstring(L, 4) ? lua_tostring(L, 4) : ed->MepmlCurrentFile();
    const std::string base = path.empty() ? std::string(".") : std::filesystem::path(path).parent_path().string();
    std::string err;
    std::string source;
    switch (from) {
        case mepml::Format::Mepml: source = text; break;
        case mepml::Format::Markdown: source = mepml::FromMarkdown(text); break;
        case mepml::Format::Org: source = mepml::FromOrg(text); break;
        case mepml::Format::Html: source = mepml::FromHtml(text); break;
        case mepml::Format::Rtf: source = mepml::FromRtf(text); break;
        default: err = "cannot read " + std::string(lua_tostring(L, 2)) + " text (mepml, md, org, html, rtf)";
    }
    if (err.empty()) {
        auto split = [](const std::string &t) {
            std::vector<std::string> lines;
            size_t pos = 0;
            while (pos < t.size()) {
                size_t nl = t.find('\n', pos);
                if (nl == std::string::npos) nl = t.size();
                std::string l = t.substr(pos, nl - pos);
                if (!l.empty() && l.back() == '\r') l.pop_back();
                lines.push_back(l);
                pos = nl + 1;
            }
            return lines;
        };
        const std::vector<std::string> lines = split(source);
        auto read = [&split](const std::string &p, std::vector<std::string> *out) {
            std::ifstream f(p, std::ios::binary);
            if (!f) return false;
            std::string all((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
            *out = split(all);
            return true;
        };
        const std::vector<std::string> tags = mepml::ExportTags(to, mepml::Parse(lines));
        const mepml::Document doc = mepml::ParseForExport(path, lines, read, tags);
        std::string out;
        switch (to) {
            case mepml::Format::Mepml: out = source; break;
            case mepml::Format::Markdown: out = mepml::ToMarkdown(doc); break;
            case mepml::Format::Org: out = mepml::ToOrg(doc); break;
            case mepml::Format::Html: out = mepml::ToHtmlFor(doc); break;
            case mepml::Format::Text: out = mepml::ToPlainText(doc); break;
            case mepml::Format::Latex: out = mepml::ToLatex(doc, base); break;
            default: err = "cannot write " + std::string(lua_tostring(L, 3)) + " text (mepml, md, org, html, txt, tex)";
        }
        if (err.empty()) {
            lua_pushlstring(L, out.data(), out.size());
            return 1;
        }
    }
    lua_pushnil(L);
    lua_pushstring(L, err.c_str());
    return 2;
}

// mep.mepml_header_toggle() -> "folded" | "unfolded" | nil: folds every
// document header (run of `//?` lines) in the current mepml buffer, or
// unfolds them all when they already are; nil when there is none.
/**
 * @brief Implements mep.mepml_header_toggle(): folds or unfolds the current mepml buffer's document headers.
 * @param L Lua state.
 * @return Number of values pushed (1: "folded", "unfolded" or nil).
 */
int l_mepml_header_toggle(lua_State *L) {
    const int r = GetEditor(L)->MepmlToggleHeaderFolds();
    if (r < 0) lua_pushnil(L);
    else lua_pushstring(L, r == 1 ? "folded" : "unfolded");
    return 1;
}

// mep.mepml_tab_cycle(delta) -> string: shows the next (1) or previous (-1)
// tab of the \tabs set the cursor is in, or the first set below it; the
// title now shown, "" when there is no set.
/**
 * @brief Implements mep.mepml_tab_cycle(): switches the shown tab of the current mepml buffer's nearest \tabs set.
 * @param L Lua state.
 * @return Number of values pushed (1: the title shown, or "").
 */
int l_mepml_tab_cycle(lua_State *L) {
    const int delta = static_cast<int>(luaL_optinteger(L, 1, 1));
    lua_pushstring(L, GetEditor(L)->MepmlCycleTab(delta).c_str());
    return 1;
}

// mep.mepml_raw_toggle() -> bool / mep.mepml_raw() -> bool: the current
// mepml buffer shown raw (its tree-sitter colours only) or rendered --
// Buffer::mepml_raw. The toggle returns the new state, true = raw.
/**
 * @brief Implements mep.mepml_raw_toggle(): flips the current mepml buffer between raw and rendered.
 * @param L Lua state.
 * @return Number of values pushed (1: the new state, true = raw text).
 */
int l_mepml_raw_toggle(lua_State *L) {
    lua_pushboolean(L, GetEditor(L)->MepmlToggleRaw());
    return 1;
}

/**
 * @brief Implements mep.mepml_raw(): whether the current buffer shows its mepml as raw text.
 * @param L Lua state.
 * @return Number of values pushed (1: the state).
 */
int l_mepml_raw(lua_State *L) {
    Editor *ed = GetEditor(L);
    lua_pushboolean(L, ed->MepmlRaw(ed->CurrentBufferId()));
    return 1;
}

// mep.mepml_view_toggle() -> bool / mep.mepml_view() -> bool: the current
// mepml buffer's view mode -- rendered on every line, the cursor's
// included (Buffer::mepml_view). The toggle returns the new state, true =
// view mode; entering it leaves raw text (Buffer::mepml_raw).
/**
 * @brief Implements mep.mepml_view_toggle(): flips the current mepml buffer's view mode.
 * @param L Lua state.
 * @return Number of values pushed (1: the new state, true = view mode).
 */
int l_mepml_view_toggle(lua_State *L) {
    lua_pushboolean(L, GetEditor(L)->MepmlToggleView());
    return 1;
}

/**
 * @brief Implements mep.mepml_view(): whether the current buffer is in mepml view mode.
 * @param L Lua state.
 * @return Number of values pushed (1: the state).
 */
int l_mepml_view(lua_State *L) {
    Editor *ed = GetEditor(L);
    lua_pushboolean(L, ed->MepmlView(ed->CurrentBufferId()));
    return 1;
}

// mep.html_view_toggle() -> bool | nil: the current .html/.htm buffer
// flipped between its rendered browser view and its source text
// (Editor::HtmlToggleView; :HtmlViewToggle). True when it is now rendered,
// false when it now shows its source, nil when the buffer is not an HTML
// file.
/**
 * @brief Implements mep.html_view_toggle(): flips the current HTML buffer between rendered and source views.
 * @param L Lua state.
 * @return Number of values pushed (1: true rendered, false source, nil not an HTML buffer).
 */
int l_html_view_toggle(lua_State *L) {
    const int r = GetEditor(L)->HtmlToggleView();
    if (r < 0) lua_pushnil(L);
    else lua_pushboolean(L, r == 1);
    return 1;
}

// mep.svg_view_toggle() -> bool | nil: the current .svg buffer flipped
// between the image viewer's picture and its source text
// (Editor::SvgToggleView; :SvgViewToggle). True when it now shows the
// picture, false the source, nil when the buffer is not an SVG file.
/**
 * @brief Implements mep.svg_view_toggle(): flips the current SVG buffer between picture and source.
 * @param L Lua state.
 * @return Number of values pushed (1: true picture, false source, nil not an SVG buffer).
 */
int l_svg_view_toggle(lua_State *L) {
    const int r = GetEditor(L)->SvgToggleView();
    if (r < 0) lua_pushnil(L);
    else lua_pushboolean(L, r == 1);
    return 1;
}

// mep.mepml_present(mode?) -> true | nil, err: presents the current mepml
// document's slides (Editor::MepmlPresentStart), `mode` "fill" (the
// default: the pane takes the editor area) or "full" (the window goes full
// screen). While presenting, switches between the two.
/**
 * @brief Implements mep.mepml_present(mode?): starts presenting the current mepml document's slides.
 * @param L Lua state.
 * @return Number of values pushed (1: true, or 2: nil and the reason).
 */
int l_mepml_present(lua_State *L) {
    const std::string mode = luaL_optstring(L, 1, "fill");
    if (mode != "fill" && mode != "full") return luaL_error(L, "mep.mepml_present: mode is 'fill' or 'full'");
    std::string err;
    if (GetEditor(L)->MepmlPresentStart(mode == "full", &err)) {
        lua_pushboolean(L, 1);
        return 1;
    }
    lua_pushnil(L);
    lua_pushstring(L, err.c_str());
    return 2;
}

// mep.mepml_present_stop(): ends the presentation, back at the slide shown.
/**
 * @brief Implements mep.mepml_present_stop(): ends the running mepml presentation.
 * @param L Lua state.
 * @return Number of values pushed (0).
 */
int l_mepml_present_stop(lua_State *L) {
    GetEditor(L)->MepmlPresentStop();
    return 0;
}

// mep.mepml_present_goto(n): shows page n (1-based; the title page is 1
// when there is one).
/**
 * @brief Implements mep.mepml_present_goto(n): shows page n of the running presentation.
 * @param L Lua state.
 * @return Number of values pushed (0).
 */
int l_mepml_present_goto(lua_State *L) {
    GetEditor(L)->MepmlPresentGoto(static_cast<int>(luaL_checkinteger(L, 1)) - 1);
    return 0;
}

// mep.mepml_present_caret(on): turns the presentation's caret mode on or off.
/**
 * @brief Implements mep.mepml_present_caret(on): a cursor in the presented slide, or none.
 * @param L Lua state.
 * @return Number of values pushed (0).
 */
int l_mepml_present_caret(lua_State *L) {
    GetEditor(L)->MepmlPresentSetCaret(lua_toboolean(L, 1) != 0);
    return 0;
}

// mep.mepml_present_info() -> {page=, pages=, mode=, caret=} | nil.
/**
 * @brief Implements mep.mepml_present_info(): the running presentation's state, or nil.
 * @param L Lua state.
 * @return Number of values pushed (1).
 */
int l_mepml_present_info(lua_State *L) {
    const Editor *ed = GetEditor(L);
    if (!ed->MepmlPresentActive()) {
        lua_pushnil(L);
        return 1;
    }
    lua_newtable(L);
    lua_pushinteger(L, ed->MepmlPresentPage() + 1);
    lua_setfield(L, -2, "page");
    lua_pushinteger(L, ed->MepmlPresentPageCount());
    lua_setfield(L, -2, "pages");
    lua_pushstring(L, ed->MepmlPresentFullscreen() ? "full" : "fill");
    lua_setfield(L, -2, "mode");
    lua_pushboolean(L, ed->MepmlPresentCaret() ? 1 : 0);
    lua_setfield(L, -2, "caret");
    return 1;
}

// mep.math_render_fast(body, px, path) -> bool: sets a LaTeX fragment
// (`$..$`, `\[..\]` ...) with the editor's own typesetter at `px` and
// writes it to `path` as a PNG shaped like the TeX renders -- the
// instant stand-in a presentation shows while TeX works.
/**
 * @brief Implements mep.math_render_fast(body, px, path): renders a math fragment in-process to a PNG.
 * @param L Lua state.
 * @return Number of values pushed (1: whether it was written).
 */
int l_math_render_fast(lua_State *L) {
    const std::string body = luaL_checkstring(L, 1);
    const float px = static_cast<float>(luaL_checknumber(L, 2));
    const std::string path = luaL_checkstring(L, 3);
    lua_pushboolean(L, MathRenderFastPng(body, px, path) ? 1 : 0);
    return 1;
}

// mep.pdf_rasterize(pdf, png, dpi[, page]) -> true | nil, err: one page
// (1-based, default 1) of a PDF as a PNG, by mep's own renderer -- the
// in-house `pdftoppm -png -r dpi -singlefile` (tex_rasterizer = builtin).
/**
 * @brief Implements mep.pdf_rasterize(pdf, png, dpi[, page]): rasterizes one PDF page to a PNG in-process.
 * @param L Lua state.
 * @return Number of values pushed (true, or nil and the reason).
 */
int l_pdf_rasterize(lua_State *L) {
    const std::string pdf = luaL_checkstring(L, 1);
    const std::string png = luaL_checkstring(L, 2);
    const double dpi = luaL_checknumber(L, 3);
    const int page = static_cast<int>(luaL_optinteger(L, 4, 1)) - 1;
    std::string err;
    if (PdfRasterizeToPng(pdf, png, dpi, page, &err)) {
        lua_pushboolean(L, 1);
        return 1;
    }
    lua_pushnil(L);
    lua_pushstring(L, err.c_str());
    return 2;
}

// mep.tex_command(engine, system_command, builtin_tool, tex, outdir[, keep_logs])
// -> {argv=, exe=, reruns=, leaves_files=}: the TeX switch's command table
// (tex/tex_backend.h), shared with mep-mepml so the two cannot spell an
// engine differently. kBuiltinTex's mep.tex_compile runs what it returns.
/**
 * @brief Implements mep.tex_command(...): the argv and traits of one TeX compile.
 * @param L Lua state.
 * @return Number of values pushed (1: the command table).
 */
int l_tex_command(lua_State *L) {
    const TexCommand c = TexCompileCommand(luaL_checkstring(L, 1), luaL_optstring(L, 2, ""),
                                           luaL_optstring(L, 3, "mep-tex"), luaL_checkstring(L, 4),
                                           luaL_checkstring(L, 5), lua_toboolean(L, 6) != 0);
    lua_createtable(L, 0, 4);
    lua_createtable(L, static_cast<int>(c.argv.size()), 0);
    for (size_t i = 0; i < c.argv.size(); i++) {
        lua_pushstring(L, c.argv[i].c_str());
        lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
    }
    lua_setfield(L, -2, "argv");
    lua_pushstring(L, c.exe.c_str());
    lua_setfield(L, -2, "exe");
    lua_pushboolean(L, c.reruns ? 1 : 0);
    lua_setfield(L, -2, "reruns");
    lua_pushboolean(L, c.leaves_files ? 1 : 0);
    lua_setfield(L, -2, "leaves_files");
    return 1;
}

// mep.tex_system_command_names() -> {...}: the system engines offered by name.
/**
 * @brief Implements mep.tex_system_command_names(): the TeX system engines known by name.
 * @param L Lua state.
 * @return Number of values pushed (1: an array of names).
 */
int l_tex_system_command_names(lua_State *L) {
    const std::vector<std::string> &names = TexSystemCommandNames();
    lua_createtable(L, static_cast<int>(names.size()), 0);
    for (size_t i = 0; i < names.size(); i++) {
        lua_pushstring(L, names[i].c_str());
        lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
    }
    return 1;
}

// mep.tex_error_line(lines) -> string | nil: the line of a TeX compile's
// output worth showing (tex/tex_backend.h, TexErrorLine).
/**
 * @brief Implements mep.tex_error_line(lines): picks the error line out of a TeX compile's output.
 * @param L Lua state.
 * @return Number of values pushed (1: the line, or nil).
 */
int l_tex_error_line(lua_State *L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    std::vector<std::string> lines;
    const lua_Integer n = luaL_len(L, 1);
    for (lua_Integer i = 1; i <= n; i++) {
        lua_rawgeti(L, 1, i);
        if (const char *l = lua_tostring(L, -1)) lines.emplace_back(l);
        lua_pop(L, 1);
    }
    const std::string line = TexErrorLine(lines);
    if (line.empty()) {
        lua_pushnil(L);
    } else {
        lua_pushstring(L, line.c_str());
    }
    return 1;
}

// mep.mepml_present_warm() -> {{tex=, px=}, ...} | nil: the running
// presentation's maths to render ahead (Editor::MepmlPresentTakeWarm),
// once per change; nil when there is nothing new.
/**
 * @brief Implements mep.mepml_present_warm(): the presentation's formulas to render ahead of time, or nil.
 * @param L Lua state.
 * @return Number of values pushed (1).
 */
int l_mepml_present_warm(lua_State *L) {
    const std::vector<std::pair<std::string, float>> list = GetEditor(L)->MepmlPresentTakeWarm();
    if (list.empty()) {
        lua_pushnil(L);
        return 1;
    }
    lua_createtable(L, static_cast<int>(list.size()), 0);
    lua_Integer k = 1;
    for (const auto &item : list) {
        lua_createtable(L, 0, 2);
        lua_pushstring(L, item.first.c_str());
        lua_setfield(L, -2, "tex");
        lua_pushnumber(L, static_cast<lua_Number>(item.second));
        lua_setfield(L, -2, "px");
        lua_rawseti(L, -2, k++);
    }
    return 1;
}

// mep.a11y([buffer_id]) -> doc | nil, err: the buffer's document (default:
// the current one) as a screen reader meets it -- Editor::Accessibility.
// doc = {format, title, lang, tagged,
//        read   = {{text, depth, page, row}...}   how it reads, line by line
//        tree   = {{text, depth, page, row}...}   its structure
//        issues = {{severity, code, message, page, row}...}}  what is missing
// `page` and `row` are 1-based, 0 when the line has none.
/**
 * @brief Implements mep.a11y([buffer_id]): the accessibility view of a buffer's document.
 * @param L Lua state; optional arg 1 is the buffer id.
 * @return Number of values pushed (1: the table; 2 on failure: nil, message).
 */
int l_a11y(lua_State *L) {
    Editor *ed = GetEditor(L);
    const int buffer_id = lua_isnoneornil(L, 1) ? ed->CurrentBufferId() : static_cast<int>(luaL_checkinteger(L, 1));
    a11y::Document doc;
    std::string err;
    if (!ed->Accessibility(buffer_id, &doc, &err)) {
        lua_pushnil(L);
        lua_pushstring(L, err.c_str());
        return 2;
    }
    lua_newtable(L);
    lua_pushstring(L, doc.format.c_str());
    lua_setfield(L, -2, "format");
    lua_pushlstring(L, doc.title.data(), doc.title.size());
    lua_setfield(L, -2, "title");
    lua_pushstring(L, doc.lang.c_str());
    lua_setfield(L, -2, "lang");
    lua_pushboolean(L, doc.tagged);
    lua_setfield(L, -2, "tagged");
    auto lines = [&](const char *name, const std::vector<a11y::Line> &ls) {
        lua_newtable(L);
        lua_Integer k = 1;
        for (const a11y::Line &l : ls) {
            lua_newtable(L);
            lua_pushlstring(L, l.text.data(), l.text.size());
            lua_setfield(L, -2, "text");
            lua_pushinteger(L, l.depth);
            lua_setfield(L, -2, "depth");
            lua_pushinteger(L, l.page + 1);
            lua_setfield(L, -2, "page");
            lua_pushinteger(L, l.line + 1);
            lua_setfield(L, -2, "row");
            lua_rawseti(L, -2, k++);
        }
        lua_setfield(L, -2, name);
    };
    lines("read", a11y::Read(doc));
    lines("tree", a11y::Outline(doc));
    lua_newtable(L);
    lua_Integer k = 1;
    for (const a11y::Issue &i : a11y::Check(doc)) {
        lua_newtable(L);
        lua_pushstring(L, a11y::SeverityName(i.severity));
        lua_setfield(L, -2, "severity");
        lua_pushstring(L, i.code.c_str());
        lua_setfield(L, -2, "code");
        lua_pushlstring(L, i.message.data(), i.message.size());
        lua_setfield(L, -2, "message");
        lua_pushinteger(L, i.page + 1);
        lua_setfield(L, -2, "page");
        lua_pushinteger(L, i.line + 1);
        lua_setfield(L, -2, "row");
        lua_rawseti(L, -2, k++);
    }
    lua_setfield(L, -2, "issues");
    return 1;
}

// mep.mepml_diagnostics() -> {{row=, col=, severity=, message=}, ...} (1-based).
/**
 * @brief Implements mep.mepml_diagnostics(): the parser's diagnostics for the current mepml buffer.
 * @param L Lua state.
 * @return Number of values pushed (1: the array).
 */
int l_mepml_diagnostics(lua_State *L) {
    const mepml::Document &doc = GetEditor(L)->MepmlParseCurrent(true);
    lua_newtable(L);
    lua_Integer k = 1;
    for (const mepml::Diagnostic &d : doc.diagnostics) {
        lua_newtable(L);
        lua_pushinteger(L, d.line + 1);
        lua_setfield(L, -2, "row");
        lua_pushinteger(L, d.col_start + 1);
        lua_setfield(L, -2, "col");
        lua_pushstring(L, d.severity == mepml::Diagnostic::Error ? "error" : d.severity == mepml::Diagnostic::Warning ? "warn" : "info");
        lua_setfield(L, -2, "severity");
        lua_pushlstring(L, d.message.data(), d.message.size());
        lua_setfield(L, -2, "message");
        lua_rawseti(L, -2, k++);
    }
    return 1;
}

// mep.org_table_auto_align(): realigns a table the cursor has just left
// -- see Editor::OrgTableAutoAlign. Called from the org rescan frame hook.
/**
 * @brief Implements mep.org_table_auto_align(): realigns the org table the cursor just moved out of.
 * @param L Lua state.
 * @return Number of values pushed (0).
 */
int l_org_table_auto_align(lua_State *L) {
    GetEditor(L)->OrgTableAutoAlign();
    return 0;
}

// mep.org_conceal_toggle()/mep.org_conceal_visible(): org markup
// concealment (<leader>otm). The getter exists for the same reason
// mep.org_latex_visible() does -- the scan itself has to consult the
// state, and Lua has no direct field access.
/**
 * @brief Implements mep.org_conceal_toggle(): toggles org markup concealment.
 * @param L Lua state.
 * @return Number of values pushed (1: the new state).
 */
int l_org_conceal_toggle(lua_State *L) {
    lua_pushboolean(L, GetEditor(L)->ToggleOrgConceal());
    return 1;
}

/**
 * @brief Implements mep.org_conceal_visible(): reports whether org markup concealment is on.
 * @param L Lua state.
 * @return Number of values pushed (1: the current state).
 */
int l_org_conceal_visible(lua_State *L) {
    lua_pushboolean(L, GetEditor(L)->OrgConcealVisible());
    return 1;
}

// mep.org_heading_scale_toggle(): depth-scaled headline text
// (<leader>oth) -- see Editor::OrgHeadingScaleVisible.
/**
 * @brief Implements mep.org_heading_scale_toggle(): toggles depth-scaled org headline text.
 * @param L Lua state.
 * @return Number of values pushed (1: the new state).
 */
int l_org_heading_scale_toggle(lua_State *L) {
    lua_pushboolean(L, GetEditor(L)->ToggleOrgHeadingScale());
    return 1;
}

// mep.org_plain_toggle()/mep.org_plain_visible(): plain-text (unrendered)
// display of org buffers in the *active pane* (<leader>otr) -- see
// Pane::org_plain / Editor::PaneOrgPlain. Per pane, unlike every other
// org toggle here, so the state a getter can report is the active pane's.
/**
 * @brief Implements mep.org_plain_toggle(): toggles plain-text org display in the active pane.
 * @param L Lua state.
 * @return Number of values pushed (1: the new state, true = plain text).
 */
int l_org_plain_toggle(lua_State *L) {
    lua_pushboolean(L, GetEditor(L)->ToggleOrgPlainPane());
    return 1;
}

/**
 * @brief Implements mep.org_plain_visible(): whether the active pane shows org as plain text.
 * @param L Lua state.
 * @return Number of values pushed (1: the state).
 */
int l_org_plain_visible(lua_State *L) {
    lua_pushboolean(L, GetEditor(L)->OrgPlainActivePane());
    return 1;
}

// mep.org_plain_cursor_line_toggle(): plain (undecorated) rendering of
// the cursor's own row (<leader>otc) -- see
// Editor::OrgPlainCursorLineVisible.
/**
 * @brief Implements mep.org_plain_cursor_line_toggle(): toggles plain rendering of the cursor's own row.
 * @param L Lua state.
 * @return Number of values pushed (1: the new state).
 */
int l_org_plain_cursor_line_toggle(lua_State *L) {
    lua_pushboolean(L, GetEditor(L)->ToggleOrgPlainCursorLine());
    return 1;
}

/**
 * @brief Implements mep.org_plain_cursor_line_visible(): reports whether the cursor's own row (and any math fragment it is in) renders as raw source.
 * @param L Lua state.
 * @return Number of values pushed (1: the current state).
 */
int l_org_plain_cursor_line_visible(lua_State *L) {
    lua_pushboolean(L, GetEditor(L)->OrgPlainCursorLineVisible());
    return 1;
}

// mep.org_latex_popup_toggle()/mep.org_latex_popup_visible(): the math
// preview popup over the formula being edited (<leader>otp) -- see
// Editor::OrgLatexPopupVisible.
/**
 * @brief Implements mep.org_latex_popup_toggle(): toggles the math preview popup.
 * @param L Lua state.
 * @return Number of values pushed (1: the new state).
 */
int l_org_latex_popup_toggle(lua_State *L) {
    lua_pushboolean(L, GetEditor(L)->ToggleOrgLatexPopup());
    return 1;
}

/**
 * @brief Implements mep.org_latex_popup_visible(): reports whether the formula being edited is previewed in a popup.
 * @param L Lua state.
 * @return Number of values pushed (1: the current state).
 */
int l_org_latex_popup_visible(lua_State *L) {
    lua_pushboolean(L, GetEditor(L)->OrgLatexPopupVisible());
    return 1;
}

// mep.mepml_alt_popup_toggle()/mep.mepml_alt_popup_visible(): the alt
// text popup over a hovered mepml block (<leader>ota) -- see
// Editor::MepmlAltPopupVisible, which starts off.
/**
 * @brief Implements mep.mepml_alt_popup_toggle(): toggles the mepml alt text popup.
 * @param L Lua state.
 * @return Number of values pushed (1: the new state).
 */
int l_mepml_alt_popup_toggle(lua_State *L) {
    lua_pushboolean(L, GetEditor(L)->ToggleMepmlAltPopup());
    return 1;
}

/**
 * @brief Implements mep.mepml_alt_popup_visible(): reports whether a hovered mepml block shows its alt text in a popup.
 * @param L Lua state.
 * @return Number of values pushed (1: the current state).
 */
int l_mepml_alt_popup_visible(lua_State *L) {
    lua_pushboolean(L, GetEditor(L)->MepmlAltPopupVisible());
    return 1;
}

// mep.org_table_wrap_toggle()/mep.org_table_wrap_scan(): wrapped
// rendering of a table too wide for `:set textwidth` (<leader>otw) --
// see Editor::OrgTableWrapVisible/OrgTableWrapScan. The scan rides the
// same per-frame org hook as mep.org_table_auto_align, since it is
// cursor-driven too (the table the cursor is in stays unwrapped).
/**
 * @brief Implements mep.org_table_wrap_toggle(): toggles wrapped rendering of over-wide org tables.
 * @param L Lua state.
 * @return Number of values pushed (1: the new state).
 */
int l_org_table_wrap_toggle(lua_State *L) {
    lua_pushboolean(L, GetEditor(L)->ToggleOrgTableWrap());
    return 1;
}

/**
 * @brief Implements mep.org_table_wrap_scan([force]): rebuilds the wrapped display layout for over-wide org tables.
 * @param L Lua state (arg 1: optional boolean, re-plan even when only the cursor moved).
 * @return Number of values pushed (0).
 */
int l_org_table_wrap_scan(lua_State *L) {
    // An optional `force`: the edit hook passes true (the text changed
    // under every table), the per-frame cursor hook passes nothing and
    // lets the scan early-out when the cursor didn't cross a table.
    GetEditor(L)->OrgTableWrapScan(lua_toboolean(L, 1) != 0);
    return 0;
}

/**
 * @brief Implements mep.org_table_wrap_stale(): whether a table's inline maths rendered since its layout was planned.
 * @param L Lua state.
 * @return Number of values pushed (1: the flag).
 */
int l_org_table_wrap_stale(lua_State *L) {
    lua_pushboolean(L, GetEditor(L)->OrgTableWrapStale());
    return 1;
}

// mep.md_toggle_checkbox()/mep.md_fold()/mep.md_table_align()/
// mep.md_table_insert_row()/mep.md_table_insert_col(): kBuiltinMarkdown's
// (main.cpp) checkbox toggle, fold computation, and GFM table commands --
// see the matching Editor:: methods (editor.cpp) for the ported logic.
// Bound directly under their original mep.* names since each is now
// fully self-contained in C++, with no surrounding Lua glue left to keep.
/**
 * @brief Implements mep.md_toggle_checkbox(): toggles the Markdown checkbox on the current line.
 * @param L Lua state.
 * @return Number of values pushed (0).
 */
int l_md_toggle_checkbox(lua_State *L) {
    GetEditor(L)->MdToggleCheckbox();
    return 0;
}
/**
 * @brief Implements mep.md_fold(): computes Markdown heading-based folds for the current buffer.
 * @param L Lua state.
 * @return Number of values pushed (0).
 */
int l_md_fold(lua_State *L) {
    GetEditor(L)->MdComputeFolds();
    return 0;
}
/**
 * @brief Implements mep.md_table_align(): reflows the GFM table under the cursor into aligned columns.
 * @param L Lua state.
 * @return Number of values pushed (0).
 */
int l_md_table_align(lua_State *L) {
    GetEditor(L)->MdTableAlign();
    return 0;
}
/**
 * @brief Implements mep.md_table_insert_row(): inserts a new row into the GFM table under the cursor.
 * @param L Lua state.
 * @return Number of values pushed (0).
 */
int l_md_table_insert_row(lua_State *L) {
    GetEditor(L)->MdTableInsertRow();
    return 0;
}
/**
 * @brief Implements mep.md_table_insert_col(): inserts a new column into the GFM table under the cursor.
 * @param L Lua state.
 * @return Number of values pushed (0).
 */
int l_md_table_insert_col(lua_State *L) {
    GetEditor(L)->MdTableInsertCol();
    return 0;
}

// mep.md_conceal_scan(ns): the link/emphasis concealment scan itself
// (Editor::MdConceal) -- kBuiltinMarkdown's mep.md_conceal keeps the
// namespace create/clear and the auto/filetype gating in Lua, calling
// this once those checks pass.
/**
 * @brief Implements mep.md_conceal_scan(ns): runs the link/emphasis concealment scan over the current buffer.
 * @param L Lua state; arg 1 is the namespace id.
 * @return Number of values pushed (0).
 */
int l_md_conceal_scan(lua_State *L) {
    int ns = static_cast<int>(luaL_checkinteger(L, 1));
    GetEditor(L)->MdConceal(ns);
    return 0;
}

// mep.completion_scan_buffer_words(prefix) -> array of plain word
// strings: see Editor::CompletionScanBufferWords. The caller
// (kBuiltinCompletion's mep.completion_buffer_words, main.cpp) wraps each
// into {text=w, kind='buffer'} itself, after filtering against whatever
// it's already claimed via snippet trigger names.
/**
 * @brief Implements mep.completion_scan_buffer_words(prefix): scans the current buffer for words starting with a prefix.
 * @param L Lua state; arg 1 is the prefix to match.
 * @return Number of values pushed (1: array of matching word strings).
 */
int l_completion_scan_buffer_words(lua_State *L) {
    const char *prefix = luaL_checkstring(L, 1);
    std::vector<std::string> words = GetEditor(L)->CompletionScanBufferWords(prefix);
    lua_createtable(L, static_cast<int>(words.size()), 0);
    for (size_t i = 0; i < words.size(); i++) {
        lua_pushlstring(L, words[i].data(), words[i].size());
        lua_rawseti(L, -2, static_cast<int>(i + 1));
    }
    return 1;
}

// mep.completion_path_prefix(prefix, col, line) -> dir, base or nil: see
// Editor::CompletionPathPrefixFor. `col` is mep.cursor()'s own 1-indexed
// convention.
/**
 * @brief Implements mep.completion_path_prefix(prefix, col, line): detects a path fragment ending at the cursor for path completion.
 * @param L Lua state; arg 1 is the text before the cursor, arg 2 the 1-indexed column, arg 3 the full line.
 * @return Number of values pushed (2: dir and base strings if a path prefix was found; 1: nil otherwise).
 */
int l_completion_path_prefix(lua_State *L) {
    const char *prefix = luaL_checkstring(L, 1);
    int col = static_cast<int>(luaL_checkinteger(L, 2));
    const char *line = luaL_checkstring(L, 3);
    Editor::CompletionPathPrefix r = GetEditor(L)->CompletionPathPrefixFor(prefix, col, line);
    if (!r.found) {
        lua_pushnil(L);
        return 1;
    }
    lua_pushlstring(L, r.dir.data(), r.dir.size());
    lua_pushlstring(L, r.base.data(), r.base.size());
    return 2;
}

// mep.completion_rank(items, max_items): sorts `items` (an array of
// {text=, ...} tables -- any other fields pass through untouched) by
// #text then alphabetically, capped to `max_items`. Preserves the
// original item tables verbatim (no field-shape assumptions beyond
// `text` existing) -- kBuiltinCompletion's own mep_completion_rank port.
/**
 * @brief Implements mep.completion_rank(items, max_items): sorts completion items by text length then alphabetically, capped to a maximum count.
 * @param L Lua state; arg 1 is an array of {text=, ...} item tables, optional arg 2 the maximum number of items to keep.
 * @return Number of values pushed (1: the sorted, capped array of item tables).
 */
int l_completion_rank(lua_State *L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    lua_Integer max_items = luaL_optinteger(L, 2, -1);
    lua_Integer n = static_cast<lua_Integer>(lua_rawlen(L, 1));
    struct Key {
        std::string text;
        lua_Integer priority = 0;
        lua_Integer index = 0;
    };
    std::vector<Key> keys;
    keys.reserve(static_cast<size_t>(n));
    for (lua_Integer i = 1; i <= n; i++) {
        lua_rawgeti(L, 1, i);
        lua_getfield(L, -1, "text");
        Key k;
        k.text = lua_isstring(L, -1) ? lua_tostring(L, -1) : "";
        k.index = i;
        lua_pop(L, 1);
        lua_getfield(L, -1, "priority");
        k.priority = lua_isinteger(L, -1) ? lua_tointeger(L, -1) : 0;
        lua_pop(L, 2);
        keys.push_back(std::move(k));
    }
    // Orders by an item's optional `priority` (lower first -- note buffers
    // put snippets, then LaTeX commands, ahead of buffer words), then
    // shorter completion text first, then alphabetically among equal lengths.
    std::stable_sort(keys.begin(), keys.end(), [](const Key &a, const Key &b) {
        if (a.priority != b.priority) return a.priority < b.priority;
        if (a.text.size() != b.text.size()) return a.text.size() < b.text.size();
        return a.text < b.text;
    });
    lua_Integer out_n = (max_items >= 0 && static_cast<lua_Integer>(keys.size()) > max_items)
                            ? max_items
                            : static_cast<lua_Integer>(keys.size());
    lua_createtable(L, static_cast<int>(out_n), 0);
    for (lua_Integer i = 0; i < out_n; i++) {
        lua_rawgeti(L, 1, keys[static_cast<size_t>(i)].index);
        lua_rawseti(L, -2, static_cast<int>(i + 1));
    }
    return 1;
}

// mep.set_completion_keyword_triggers(filetype, words): the statement-
// leading keywords (`{'import', 'from'}` for Python) after which the
// completion popup queries its source with no prefix typed yet -- see
// Editor::SetCompletionKeywordTriggers. An empty/absent `words` clears
// the filetype's entry, restoring the plain 2+-character rule.
/**
 * @brief Implements mep.set_completion_keyword_triggers(filetype, words): registers the statement keywords that trigger completion with no prefix.
 * @param L Lua state; arg 1 is the filetype tag, arg 2 an array of keyword strings (absent or empty clears it).
 * @return Number of values pushed (0).
 */
int l_set_completion_keyword_triggers(lua_State *L) {
    const char *filetype = luaL_checkstring(L, 1);
    std::vector<std::string> words;
    if (lua_istable(L, 2)) {
        lua_Integer n = static_cast<lua_Integer>(lua_rawlen(L, 2));
        for (lua_Integer i = 1; i <= n; i++) {
            lua_rawgeti(L, 2, i);
            if (lua_isstring(L, -1)) words.emplace_back(lua_tostring(L, -1));
            lua_pop(L, 1);
        }
    }
    GetEditor(L)->SetCompletionKeywordTriggers(filetype, std::move(words));
    return 0;
}

// mep.completion_invalidate(): see Editor::InvalidateCompletionQuery --
// what an async completion source calls once a response has landed, so
// the popup asks again at an unchanged cursor instead of waiting for the
// next keystroke.
/**
 * @brief Implements mep.completion_invalidate(): drops the completion popup's "already queried this prefix" throttle.
 * @param L Lua state.
 * @return Number of values pushed (0).
 */
int l_completion_invalidate(lua_State *L) {
    GetEditor(L)->InvalidateCompletionQuery();
    return 0;
}

// mep.snippet_splice(row, before, after, body): see Editor::SnippetSplice.
// `row` is mep.cursor()'s own 1-indexed convention (converted here);
// `body` is a plain array of template-line strings.
/**
 * @brief Implements mep.snippet_splice(row, before, after, body): splices a multi-line snippet body into the buffer at a row.
 * @param L Lua state; arg 1 is the 1-indexed row, arg 2 the text before the insertion point, arg 3 the text after it, arg 4 an array of template-line strings.
 * @return Number of values pushed (0).
 */
int l_snippet_splice(lua_State *L) {
    int row = static_cast<int>(luaL_checkinteger(L, 1)) - 1;
    const char *before = luaL_checkstring(L, 2);
    const char *after = luaL_checkstring(L, 3);
    luaL_checktype(L, 4, LUA_TTABLE);
    std::vector<std::string> body;
    lua_Integer n = static_cast<lua_Integer>(lua_rawlen(L, 4));
    for (lua_Integer i = 1; i <= n; i++) {
        lua_rawgeti(L, 4, i);
        body.emplace_back(luaL_optstring(L, -1, ""));
        lua_pop(L, 1);
    }
    GetEditor(L)->SnippetSplice(row, before, after, body);
    return 0;
}

// mep.snippet_jump(delta): see Editor::SnippetJump. Bound directly under
// its original name -- MepSnippetNext/MepSnippetPrev call it unchanged.
/**
 * @brief Implements mep.snippet_jump(delta): moves to the next/previous snippet tab-stop.
 * @param L Lua state; arg 1 is the jump direction/count.
 * @return Number of values pushed (0).
 */
int l_snippet_jump(lua_State *L) {
    int delta = static_cast<int>(luaL_checkinteger(L, 1));
    GetEditor(L)->SnippetJump(delta);
    return 0;
}

// mep.snippet_active() -> bool. See Editor::SnippetActive: true while a
// spliced snippet's tabstop state is live, i.e. a snippet_jump would
// actually move. The insert-Tab hook uses this to route Tab between
// tabstop jumping and trigger expansion.
/**
 * @brief Implements mep.snippet_active(): returns whether a snippet's tabstop state is live.
 * @param L Lua state.
 * @return Number of values pushed (1: boolean).
 */
int l_snippet_active(lua_State *L) {
    lua_pushboolean(L, GetEditor(L)->SnippetActive());
    return 1;
}

// mep.snippet_choice_cycle(dir) -> bool: see Editor::SnippetChoiceCycle.
/**
 * @brief Implements mep.snippet_choice_cycle(dir): cycles the active choice stop.
 * @param L Lua state; arg 1 is the direction (1 or -1, default 1).
 * @return Number of values pushed (1: whether a choice stop was active).
 */
int l_snippet_choice_cycle(lua_State *L) {
    int dir = static_cast<int>(luaL_optinteger(L, 1, 1));
    lua_pushboolean(L, GetEditor(L)->SnippetChoiceCycle(dir < 0 ? -1 : 1));
    return 1;
}

// mep.snippet_info() -> {depth=, num=, s_row=, s_col=, e_row=, e_col=,
// selected=, choice=}: the innermost snippet session's current stop
// (rows/cols 1-indexed, e exclusive); depth 0 when none is open.
/**
 * @brief Implements mep.snippet_info(): describes the innermost snippet session's current stop.
 * @param L Lua state.
 * @return Number of values pushed (1: table).
 */
int l_snippet_info(lua_State *L) {
    const Editor::SnippetInfo info = GetEditor(L)->SnippetInfoNow();
    lua_createtable(L, 0, 8);
    lua_pushinteger(L, info.depth);
    lua_setfield(L, -2, "depth");
    lua_pushinteger(L, info.num);
    lua_setfield(L, -2, "num");
    lua_pushinteger(L, info.s.row + 1);
    lua_setfield(L, -2, "s_row");
    lua_pushinteger(L, info.s.col + 1);
    lua_setfield(L, -2, "s_col");
    lua_pushinteger(L, info.e.row + 1);
    lua_setfield(L, -2, "e_row");
    lua_pushinteger(L, info.e.col + 1);
    lua_setfield(L, -2, "e_col");
    lua_pushboolean(L, info.selected);
    lua_setfield(L, -2, "selected");
    lua_pushboolean(L, info.choice);
    lua_setfield(L, -2, "choice");
    return 1;
}

// mep.snippet_parse(body) -> lines, stops: a snippet body (an array of
// template lines) expanded exactly as mep.snippet_splice would insert it,
// without touching any buffer. `lines` is the plain text; `stops` is an
// array of {num=, s_row=, s_col=, e_row=, e_col=, choices={...}} (rows and
// cols 1-indexed into `lines`, e exclusive), ordered by num with the exit
// point ($0) last. The snippets picker's preview is built on it.
/**
 * @brief Implements mep.snippet_parse(body): expands snippet template lines into text plus tabstop positions.
 * @param L Lua state; arg 1 is the array of template lines.
 * @return Number of values pushed (2: the expanded lines and the stops).
 */
int l_snippet_parse(lua_State *L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    std::vector<std::string> body;
    const lua_Integer n = static_cast<lua_Integer>(lua_rawlen(L, 1));
    for (lua_Integer i = 1; i <= n; i++) {
        lua_rawgeti(L, 1, i);
        size_t len = 0;
        const char *line = lua_tolstring(L, -1, &len);
        body.emplace_back(line ? std::string(line, len) : std::string());
        lua_pop(L, 1);
    }
    std::vector<std::string> lines;
    std::vector<Editor::SnippetStop> stops;
    std::vector<Editor::SnippetMirror> mirrors;
    Editor::SnippetParse(body, &lines, &stops, &mirrors);
    lua_createtable(L, static_cast<int>(lines.size()), 0);
    for (size_t i = 0; i < lines.size(); i++) {
        lua_pushlstring(L, lines[i].data(), lines[i].size());
        lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
    }
    lua_createtable(L, static_cast<int>(stops.size()), 0);
    for (size_t i = 0; i < stops.size(); i++) {
        const Editor::SnippetStop &st = stops[i];
        lua_createtable(L, 0, 6);
        lua_pushinteger(L, st.num);
        lua_setfield(L, -2, "num");
        lua_pushinteger(L, st.s.row + 1);
        lua_setfield(L, -2, "s_row");
        lua_pushinteger(L, st.s.col + 1);
        lua_setfield(L, -2, "s_col");
        lua_pushinteger(L, st.e.row + 1);
        lua_setfield(L, -2, "e_row");
        lua_pushinteger(L, st.e.col + 1);
        lua_setfield(L, -2, "e_col");
        lua_createtable(L, static_cast<int>(st.choices.size()), 0);
        for (size_t c = 0; c < st.choices.size(); c++) {
            lua_pushlstring(L, st.choices[c].data(), st.choices[c].size());
            lua_rawseti(L, -2, static_cast<lua_Integer>(c + 1));
        }
        lua_setfield(L, -2, "choices");
        lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
    }
    return 2;
}

// mep.completion_state() -> {open=, selected=, items={text...}}: the
// Insert-mode completion menu as it stands (selected is 1-indexed).
/**
 * @brief Implements mep.completion_state(): reports whether the completion menu is open and what it lists.
 * @param L Lua state.
 * @return Number of values pushed (1: table).
 */
int l_completion_state(lua_State *L) {
    Editor *ed = GetEditor(L);
    lua_createtable(L, 0, 3);
    lua_pushboolean(L, ed->IsCompletionOpen());
    lua_setfield(L, -2, "open");
    lua_pushinteger(L, ed->CompletionSelected() + 1);
    lua_setfield(L, -2, "selected");
    const auto &items = ed->CompletionItems();
    lua_createtable(L, static_cast<int>(items.size()), 0);
    for (size_t i = 0; i < items.size(); i++) {
        lua_pushstring(L, items[i].text.c_str());
        lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
    }
    lua_setfield(L, -2, "items");
    return 1;
}

// mep.insert_typed_count() -> integer: printable keys typed in Insert mode
// so far. The autosnippet poller watches it, since a keystroke that
// replaced a selected placeholder shrinks the line instead of growing it.
/**
 * @brief Implements mep.insert_typed_count(): the Insert-mode typed-character counter.
 * @param L Lua state.
 * @return Number of values pushed (1: integer).
 */
int l_insert_typed_count(lua_State *L) {
    lua_pushinteger(L, static_cast<lua_Integer>(GetEditor(L)->InsertTypedCount()));
    return 1;
}


// mep.ts_apply_captures(ns, captures, hl_map, row_offset): resolves each
// capture's highlight group via hl_map (falling back to the capture's
// first dot-segment, e.g. 'function.builtin' -> 'function', mirroring
// nvim's own capture-group fallback convention) and adds a decoration
// for it in `ns`, with `row_offset` (default 0) added to each capture's
// row -- the capture-resolve loop kBuiltinSyntax's mep.syntax_highlight
// and its org-src-block-embedded highlighting both used to repeat by
// hand (a local mep_ts_resolve_hl + mep.deco_add). `captures` is
// mep.ts_captures's own 1-indexed output shape; `row_offset` is added
// post-1-indexing (0 for a top-level call, a block's header row for an
// org-embedded one). An optional `priority` (default 0) goes on every
// decoration: org's src blocks are drawn over the document's own layer,
// which lives in another namespace.
/**
 * @brief Implements mep.ts_apply_captures(ns, captures, hl_map[, row_offset[, priority]]): resolves each Treesitter capture to a highlight group via hl_map and adds a decoration for it.
 * @param L Lua state; arg 1 is the namespace id, arg 2 an array of capture spans (mep.ts_captures's shape), arg 3 a capture-name-to-highlight-group table, optional arg 4 a row offset added to each capture's row (default 0), optional arg 5 the decorations' priority (default 0).
 * @return Number of values pushed (0).
 */
int l_ts_apply_captures(lua_State *L) {
    int ns = static_cast<int>(luaL_checkinteger(L, 1));
    luaL_checktype(L, 2, LUA_TTABLE);
    luaL_checktype(L, 3, LUA_TTABLE);
    int row_offset = static_cast<int>(luaL_optinteger(L, 4, 0));
    const int priority = static_cast<int>(luaL_optinteger(L, 5, 0));

    std::unordered_map<std::string, std::string> hl_map;
    lua_pushnil(L);
    while (lua_next(L, 3) != 0) {
        if (lua_type(L, -2) == LUA_TSTRING && lua_isstring(L, -1)) {
            hl_map[lua_tostring(L, -2)] = lua_tostring(L, -1);
        }
        lua_pop(L, 1);
    }

    Editor *ed = GetEditor(L);
    lua_Integer n = static_cast<lua_Integer>(lua_rawlen(L, 2));
    for (lua_Integer i = 1; i <= n; i++) {
        lua_rawgeti(L, 2, i);
        luaL_checktype(L, -1, LUA_TTABLE);
        lua_getfield(L, -1, "row");
        int row = static_cast<int>(luaL_optinteger(L, -1, 1)) - 1;
        lua_pop(L, 1);
        lua_getfield(L, -1, "col_start");
        int col_start = static_cast<int>(luaL_optinteger(L, -1, 1)) - 1;
        lua_pop(L, 1);
        lua_getfield(L, -1, "col_end");
        int col_end = static_cast<int>(luaL_optinteger(L, -1, col_start + 1)) - 1;
        lua_pop(L, 1);
        lua_getfield(L, -1, "capture");
        std::string capture = lua_isstring(L, -1) ? lua_tostring(L, -1) : "";
        lua_pop(L, 1);
        lua_pop(L, 1);  // the capture table itself

        auto it = hl_map.find(capture);
        if (it == hl_map.end()) {
            size_t dot = capture.find('.');
            std::string base = dot == std::string::npos ? capture : capture.substr(0, dot);
            it = hl_map.find(base);
        }
        if (it != hl_map.end()) {
            Decoration d;
            d.row = row + row_offset;
            d.col_start = col_start;
            d.col_end = col_end;
            d.hl_group = it->second;
            d.priority = priority;
            ed->AddDecoration(ns, d);
        }
    }
    return 0;
}

// mep.ts_highlight(ns, filetype, text, hl_map[, row_offset[, cache_key]])
// -> true, or nil when `filetype` has no grammar: mep.ts_captures and
// mep.ts_apply_captures in one step, with no Lua table per capture in
// between. In a 16k-line mepml buffer that round trip -- a table of four
// fields for each of ~100k captures, then read back field by field --
// plus the garbage it left was a large share of every highlight pass
// (plans/MEPML_PERFORMANCE_PLAN.md). `cache_key` keeps a separate
// incremental parse tree (TreesitterHighlight), for one text of many in
// the same language: a document's code blocks.
/**
 * @brief Implements mep.ts_highlight(ns, filetype, text, hl_map[, row_offset[, cache_key]]): highlights text with its Treesitter grammar straight into decorations in `ns`.
 * @param L Lua state; arg 1 the namespace id, arg 2 the filetype, arg 3 the text, arg 4 a capture-name-to-highlight-group table, optional arg 5 a row offset (default 0), optional arg 6 a parse-cache key.
 * @return Number of values pushed (1: true, or nil if the filetype has no grammar).
 */
int l_ts_highlight(lua_State *L) {
    const int ns = static_cast<int>(luaL_checkinteger(L, 1));
    const char *filetype = luaL_checkstring(L, 2);
    size_t len = 0;
    const char *text = luaL_checklstring(L, 3, &len);
    luaL_checktype(L, 4, LUA_TTABLE);
    const int row_offset = static_cast<int>(luaL_optinteger(L, 5, 0));
    const char *cache_key = luaL_optstring(L, 6, "");
    if (!TreesitterHasGrammar(filetype)) {
        lua_pushnil(L);
        return 1;
    }
    std::unordered_map<std::string, std::string> hl_map;
    lua_pushnil(L);
    while (lua_next(L, 4) != 0) {
        if (lua_type(L, -2) == LUA_TSTRING && lua_isstring(L, -1)) hl_map[lua_tostring(L, -2)] = lua_tostring(L, -1);
        lua_pop(L, 1);
    }
    // Resolved once per distinct capture name, not once per capture.
    std::unordered_map<std::string, const std::string *> resolved;
    Editor *ed = GetEditor(L);
    // Row by row: each row's spans in the whole-text pass's order, which is
    // all the renderer's per-row draw order depends on.
    const std::vector<std::vector<TSHighlightSpan>> &rows =
        TreesitterHighlightRows(filetype, std::string(text, len), cache_key);
    size_t total = 0;
    for (const auto &row : rows) total += row.size();
    ed->ReserveDecorations(ns, total);
    for (const auto &row : rows) {
        for (const TSHighlightSpan &sp : row) {
            auto r = resolved.find(sp.capture);
            if (r == resolved.end()) {
                auto it = hl_map.find(sp.capture);
                if (it == hl_map.end()) {
                    const size_t dot = sp.capture.find('.');
                    it = hl_map.find(dot == std::string::npos ? sp.capture : sp.capture.substr(0, dot));
                }
                r = resolved.emplace(sp.capture, it == hl_map.end() ? nullptr : &it->second).first;
            }
            if (!r->second) continue;
            Decoration d;
            d.row = sp.row + row_offset;
            d.col_start = sp.col_start;
            d.col_end = sp.col_end;
            d.hl_group = *r->second;
            ed->AddDecoration(ns, std::move(d));
        }
    }
    lua_pushboolean(L, 1);
    return 1;
}

// The current buffer's text, lines joined by '\n' with no trailing
// newline -- exactly what `table.concat(lines, '\n')` over mep.get_line
// produced, built in one allocation instead of a Lua string per line plus
// a concat (plans/PERFORMANCE_PLAN.md 2.3).
std::string CurrentBufferText(const Editor *ed) {
    const std::vector<std::string> &lines = ed->CurrentBuffer().lines;
    size_t total = lines.empty() ? 0 : lines.size() - 1;
    for (const std::string &l : lines) total += l.size();
    std::string text;
    text.reserve(total);
    for (size_t i = 0; i < lines.size(); i++) {
        if (i) text += '\n';
        text += lines[i];
    }
    return text;
}

// mep.buffer_text() -> the current buffer as one string (see CurrentBufferText).
int l_buffer_text(lua_State *L) {
    const std::string text = CurrentBufferText(GetEditor(L));
    lua_pushlstring(L, text.data(), text.size());
    return 1;
}

// mep.get_lines([first[, last]]) -> array of the current buffer's lines
// first..last (1-indexed, inclusive, clamped; default the whole buffer) --
// one call where a loop of mep.get_line made a C call per line.
int l_get_lines(lua_State *L) {
    const std::vector<std::string> &lines = GetEditor(L)->CurrentBuffer().lines;
    const lua_Integer n = static_cast<lua_Integer>(lines.size());
    lua_Integer first = std::max<lua_Integer>(1, luaL_optinteger(L, 1, 1));
    lua_Integer last = std::min<lua_Integer>(n, luaL_optinteger(L, 2, n));
    lua_createtable(L, static_cast<int>(std::max<lua_Integer>(0, last - first + 1)), 0);
    for (lua_Integer i = first; i <= last; i++) {
        const std::string &l = lines[static_cast<size_t>(i - 1)];
        lua_pushlstring(L, l.data(), l.size());
        lua_rawseti(L, -2, i - first + 1);
    }
    return 1;
}

namespace {
/** @brief Removes every non-overlapping occurrence of `pat`, left to right (Lua's gsub(pat, '') for a literal). */
std::string EraseAll(const std::string &s, const char *pat) {
    const size_t n = std::strlen(pat);
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size();) {
        if (s.compare(i, n, pat) == 0) {
            i += n;
            continue;
        }
        out += s[i++];
    }
    return out;
}
}  // namespace

/**
 * @brief Implements mep.in_mathzone(row, col): whether the text before a 1-indexed position is inside LaTeX maths.
 * @param L Lua state; arg 1 the 1-indexed row, arg 2 the 1-indexed column (bytes before it are read).
 * @return Number of values pushed (1: the flag).
 *
 * kBuiltinMathSnippets' mep_in_mathzone, rule for rule (its comment says
 * what each rule is for): up to 500 rows back, a blank line or headline
 * closes `$`/`\(`/`\[`, a maths environment's depth carries across them,
 * `\\` and `\$` are dropped first. In Lua it walked every character of
 * those rows, up to three times a keystroke, which under a table full of
 * formulas was a large part of what typing cost.
 */
int l_in_mathzone(lua_State *L) {
    static const std::unordered_set<std::string> kEnvs = {
        "equation", "align",   "alignat", "gather",  "multline", "flalign",     "math",  "displaymath", "array",   "cases",
        "matrix",   "pmatrix", "bmatrix", "Bmatrix", "vmatrix",  "Vmatrix",     "smallmatrix", "split", "aligned", "gathered"};
    const int row = static_cast<int>(luaL_checkinteger(L, 1));
    const lua_Integer col = luaL_checkinteger(L, 2);
    Editor *ed = GetEditor(L);
    bool inl = false, display = false;
    int depth = 0;
    auto alpha = [](char c) { return std::isalpha(static_cast<unsigned char>(c)) != 0; };
    for (int r = std::max(1, row - 500); r <= row; r++) {
        std::string line = ed->GetLineForLua(r - 1);
        if (r == row) line = col - 1 <= 0 ? std::string() : line.substr(0, static_cast<size_t>(std::min<lua_Integer>(col - 1, static_cast<lua_Integer>(line.size()))));
        size_t k = 0;
        while (k < line.size() && std::isspace(static_cast<unsigned char>(line[k]))) k++;
        size_t stars = 0;
        while (stars < line.size() && line[stars] == '*') stars++;
        if (k == line.size() || (stars > 0 && stars < line.size() && std::isspace(static_cast<unsigned char>(line[stars])))) {
            inl = false;
            display = false;
        }
        const std::string text = EraseAll(EraseAll(line, "\\\\"), "\\$");
        const size_t n = text.size();
        for (size_t i = text.find_first_of("$\\"); i < n; i = text.find_first_of("$\\", i)) {
            if (text[i] == '$') {
                if (i + 1 < n && text[i + 1] == '$') {
                    display = !display;
                    i += 2;
                } else {
                    inl = !inl;
                    i += 1;
                }
                continue;
            }
            const char d = i + 1 < n ? text[i + 1] : '\0';
            if (d == '(' || d == '[') {
                display = true;
                i += 2;
                continue;
            }
            if (d == ')' || d == ']') {
                display = false;
                i += 2;
                continue;
            }
            // `\kw{name}` or `\kw{name*}`: Lua's '^\\(%a+){(%a+)%*?}()'.
            size_t j = i + 1;
            while (j < n && alpha(text[j])) j++;
            const std::string kw = text.substr(i + 1, j - i - 1);
            bool matched = false;
            if (!kw.empty() && j < n && text[j] == '{') {
                size_t q = j + 1;
                while (q < n && alpha(text[q])) q++;
                const std::string name = text.substr(j + 1, q - j - 1);
                if (!name.empty() && q < n && text[q] == '*') q++;
                if (!name.empty() && q < n && text[q] == '}' && kEnvs.count(name)) {
                    if (kw == "begin") {
                        depth++;
                        matched = true;
                    } else if (kw == "end") {
                        depth = std::max(0, depth - 1);
                        matched = true;
                    }
                    if (matched) i = q + 1;
                }
            }
            if (!matched) i += 1;
        }
    }
    lua_pushboolean(L, inl || display || depth > 0);
    return 1;
}

// mep.ts_highlight_buffer(ns, filetype, hl_map, cache_key) -> true, or nil
// without a grammar: mep.ts_highlight over the *whole current buffer*, read
// here rather than handed over from Lua, and written into `ns` by row
// reconciliation (Editor::ReconcileNamespaceRows) instead of clearing the
// namespace and re-adding every span -- after a keystroke only the rows
// whose highlighting actually changed are touched. `ns` must be used for
// nothing else (mep.syntax_highlight's plain-filetype path).
int l_ts_highlight_buffer(lua_State *L) {
    const int ns = static_cast<int>(luaL_checkinteger(L, 1));
    const char *filetype = luaL_checkstring(L, 2);
    luaL_checktype(L, 3, LUA_TTABLE);
    const char *cache_key = luaL_optstring(L, 4, "");
    if (!TreesitterHasGrammar(filetype)) {
        lua_pushnil(L);
        return 1;
    }
    std::unordered_map<std::string, std::string> hl_map;
    lua_pushnil(L);
    while (lua_next(L, 3) != 0) {
        if (lua_type(L, -2) == LUA_TSTRING && lua_isstring(L, -1)) hl_map[lua_tostring(L, -2)] = lua_tostring(L, -1);
        lua_pop(L, 1);
    }
    Editor *ed = GetEditor(L);
    const std::string key = *cache_key ? cache_key : filetype;
    // A large buffer whose passes are slow is parsed off this thread
    // (TreesitterHighlightRowsMaybeAsync); until its answer for this text
    // arrives there may be nothing to apply yet, and the namespace keeps
    // what it has (its decorations follow line edits on their own).
    const TSRowsAnswer answer = TreesitterHighlightRowsMaybeAsync(filetype, CurrentBufferText(ed), cache_key);
    if (!answer.rows) {
        lua_pushboolean(L, 1);
        return 1;
    }
    const std::vector<std::vector<TSHighlightSpan>> &rows = *answer.rows;
    // Nothing to do when the rows are the ones last reconciled into `ns` and
    // `ns` is still exactly as that left it (same buffer, decoration count
    // and storage -- a clear or anyone else's write changes one of those):
    // the common case of a hook re-running on text it has already coloured.
    struct Applied {
        std::string key;
        uint64_t generation = 0;
        int buffer = -1;
        size_t count = 0;
        const Decoration *data = nullptr;
    };
    static std::unordered_map<int, Applied> applied;
    auto ns_state = [&](size_t *count, const Decoration **data) {
        const auto &all = ed->CurrentBufferDecorations();
        auto it = all.find(ns);
        *count = it == all.end() ? 0 : it->second.size();
        *data = it == all.end() ? nullptr : it->second.data();
    };
    const uint64_t generation = answer.generation;
    {
        size_t count = 0;
        const Decoration *data = nullptr;
        ns_state(&count, &data);
        auto it = applied.find(ns);
        if (it != applied.end() && it->second.key == key && it->second.generation == generation &&
            it->second.buffer == ed->CurrentBufferId() && it->second.count == count && it->second.data == data) {
            lua_pushboolean(L, 1);
            return 1;
        }
    }
    std::unordered_map<std::string, const std::string *> resolved;
    thread_local std::vector<Editor::RowSpanDeco> spans;
    thread_local std::vector<uint32_t> row_start;
    spans.clear();
    row_start.assign(1, 0);
    for (const auto &row : rows) {
        for (const TSHighlightSpan &sp : row) {
            auto r = resolved.find(sp.capture);
            if (r == resolved.end()) {
                auto it = hl_map.find(sp.capture);
                if (it == hl_map.end()) {
                    const size_t dot = sp.capture.find('.');
                    it = hl_map.find(dot == std::string::npos ? sp.capture : sp.capture.substr(0, dot));
                }
                r = resolved.emplace(sp.capture, it == hl_map.end() ? nullptr : &it->second).first;
            }
            if (r->second) spans.push_back({sp.col_start, sp.col_end, r->second});
        }
        row_start.push_back(static_cast<uint32_t>(spans.size()));
    }
    ed->ReconcileNamespaceRows(ns, spans, row_start);
    Applied &a = applied[ns];
    a.key = key;
    a.generation = generation;
    a.buffer = ed->CurrentBufferId();
    ns_state(&a.count, &a.data);
    lua_pushboolean(L, 1);
    return 1;
}

// mep.ts_highlight_mepml_buffer(ns, mepml_hl, code_hl, lang_ft) -> true, or
// nil without the mepml grammar: mep.syntax_highlight's mepml pass, the way
// ts_highlight_buffer does plain files -- the buffer read here, its grammar's
// spans and then each ``` code block's own language's spans (lang_ft maps a
// block's language to a filetype, else its lowercased name), written into
// `ns` by row reconciliation instead of a clear and a re-add of every span.
// `ns` must be used for nothing else.
int l_ts_highlight_mepml_buffer(lua_State *L) {
    const int ns = static_cast<int>(luaL_checkinteger(L, 1));
    luaL_checktype(L, 2, LUA_TTABLE);
    luaL_checktype(L, 3, LUA_TTABLE);
    const bool has_lang_map = lua_istable(L, 4);
    if (!TreesitterHasGrammar("mepml")) {
        lua_pushnil(L);
        return 1;
    }
    Editor *ed = GetEditor(L);
    const int buffer = ed->CurrentBufferId();
    // Per buffer: two open documents no longer evict each other's tree.
    const std::string key = "buf:" + std::to_string(buffer) + ":mepml";
    const std::string text = CurrentBufferText(ed);
    const std::vector<std::vector<TSHighlightSpan>> &rows = TreesitterHighlightRows("mepml", text, key);
    const uint64_t generation = TreesitterRowsGeneration(key);

    // Unchanged text and an untouched namespace: nothing to do (the code
    // blocks' spans come from the same text, so they are unchanged too).
    struct Applied {
        uint64_t generation = 0;
        int buffer = -1;
        size_t count = 0;
        const Decoration *data = nullptr;
    };
    static std::unordered_map<int, Applied> applied;
    auto ns_state = [&](size_t *count, const Decoration **data) {
        const auto &all = ed->CurrentBufferDecorations();
        auto it = all.find(ns);
        *count = it == all.end() ? 0 : it->second.size();
        *data = it == all.end() ? nullptr : it->second.data();
    };
    {
        size_t count = 0;
        const Decoration *data = nullptr;
        ns_state(&count, &data);
        auto it = applied.find(ns);
        if (it != applied.end() && it->second.generation == generation && it->second.buffer == buffer &&
            it->second.count == count && it->second.data == data) {
            lua_pushboolean(L, 1);
            return 1;
        }
    }

    auto read_map = [L](int idx) {
        std::unordered_map<std::string, std::string> m;
        lua_pushnil(L);
        while (lua_next(L, idx) != 0) {
            if (lua_type(L, -2) == LUA_TSTRING && lua_isstring(L, -1)) m[lua_tostring(L, -2)] = lua_tostring(L, -1);
            lua_pop(L, 1);
        }
        return m;
    };
    const std::unordered_map<std::string, std::string> mepml_hl = read_map(2), code_hl = read_map(3);
    auto resolver = [](const std::unordered_map<std::string, std::string> &hl,
                       std::unordered_map<std::string, const std::string *> &cache,
                       const std::string &capture) -> const std::string * {
        auto r = cache.find(capture);
        if (r != cache.end()) return r->second;
        auto it = hl.find(capture);
        if (it == hl.end()) {
            const size_t dot = capture.find('.');
            it = hl.find(dot == std::string::npos ? capture : capture.substr(0, dot));
        }
        return cache.emplace(capture, it == hl.end() ? nullptr : &it->second).first->second;
    };

    // The document's own spans, copied out first: `rows` lives in the
    // tree-sitter module's cache, which the code blocks' passes below use.
    std::unordered_map<std::string, const std::string *> mepml_resolved, code_resolved;
    std::vector<Editor::RowSpanDeco> doc_spans;
    std::vector<uint32_t> doc_start(1, 0);
    for (const auto &row : rows) {
        for (const TSHighlightSpan &sp : row)
            if (const std::string *hl = resolver(mepml_hl, mepml_resolved, sp.capture))
                doc_spans.push_back({sp.col_start, sp.col_end, hl});
        doc_start.push_back(static_cast<uint32_t>(doc_spans.size()));
    }
    const size_t n_rows = rows.size();

    // Each code block in its own language, with its own incremental tree
    // (keyed by the block's ordinal among blocks of that language).
    struct BlockSpan {
        size_t row;
        Editor::RowSpanDeco deco;
    };
    std::vector<BlockSpan> block_spans;
    const std::vector<std::string> &lines = ed->CurrentBuffer().lines;
    std::unordered_map<std::string, int> nth;
    for (const TSCodeBlockRange &cb : TreesitterMepmlCodeBlocks(text, key)) {
        std::string lang = cb.lang;
        for (char &c : lang) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        std::string ft = lang;
        if (has_lang_map) {
            lua_getfield(L, 4, lang.c_str());
            if (lua_isstring(L, -1)) ft = lua_tostring(L, -1);
            lua_pop(L, 1);
        }
        if (ft.empty()) continue;
        const int ordinal = ++nth[ft];
        if (!TreesitterHasGrammar(ft)) continue;
        if (cb.first_row < 0 || static_cast<size_t>(cb.last_row) >= lines.size()) continue;
        std::string body;
        for (int r = cb.first_row; r <= cb.last_row; ++r) {
            if (r > cb.first_row) body += '\n';
            body += lines[static_cast<size_t>(r)];
        }
        const std::string block_key = "mepml-block:" + std::to_string(buffer) + ":" + ft + ":" + std::to_string(ordinal);
        for (const auto &row : TreesitterHighlightRows(ft, body, block_key))
            for (const TSHighlightSpan &sp : row)
                if (const std::string *hl = resolver(code_hl, code_resolved, sp.capture))
                    block_spans.push_back({static_cast<size_t>(sp.row + cb.first_row), {sp.col_start, sp.col_end, hl}});
    }

    // Row by row: the document's spans, then the block's on top (drawn
    // later, so they win, as when they were added after).
    std::vector<Editor::RowSpanDeco> spans;
    std::vector<uint32_t> row_start;
    spans.reserve(doc_spans.size() + block_spans.size());
    row_start.reserve(n_rows + 1);
    row_start.push_back(0);
    size_t b = 0;
    for (size_t r = 0; r < n_rows; ++r) {
        spans.insert(spans.end(), doc_spans.begin() + doc_start[r], doc_spans.begin() + doc_start[r + 1]);
        while (b < block_spans.size() && block_spans[b].row < r) ++b;
        for (; b < block_spans.size() && block_spans[b].row == r; ++b) spans.push_back(block_spans[b].deco);
        row_start.push_back(static_cast<uint32_t>(spans.size()));
    }
    ed->ReconcileNamespaceRows(ns, spans, row_start);
    Applied &a = applied[ns];
    a.generation = generation;
    a.buffer = buffer;
    ns_state(&a.count, &a.data);
    lua_pushboolean(L, 1);
    return 1;
}

// mep.ts_highlight_async_ready() -> true once since the last call if a
// background highlight pass (see l_ts_highlight_buffer) has finished --
// mep.syntax_highlight's frame hook re-runs the highlight to apply it.
int l_ts_highlight_async_ready(lua_State *L) {
    lua_pushboolean(L, TreesitterAsyncResultWaiting() ? 1 : 0);
    return 1;
}

// mep.ts_fold_ranges(filetype, text) -> array of {start_row, end_row}
// (1-indexed, inclusive -- mep.fold_create's own convention), or nil if
// `filetype` has no Treesitter fold query (see treesitter.cpp's
// FoldQueryTable -- only the core compiled-in languages with real block/body
// grammar nodes have one; markdown/org keep their own heading-based fold
// providers instead). The caller (kBuiltinSyntax's mep.syntax_fold in
// main.cpp) feeds each range straight into mep.fold_create under a
// dedicated 'treesitter' provider.
/**
 * @brief Implements mep.ts_fold_ranges(filetype, text): runs the compiled-in Treesitter fold query (if any) over source text.
 * @param L Lua state; arg 1 is the filetype, arg 2 the source text.
 * @return Number of values pushed (1: array of {start_row, end_row} 1-indexed inclusive ranges, or nil if no fold query exists for filetype).
 */
int l_ts_fold_ranges(lua_State *L) {
    const char *filetype = luaL_checkstring(L, 1);
    size_t len = 0;
    const char *text = luaL_checklstring(L, 2, &len);
    if (!TreesitterHasFoldQuery(filetype)) {
        lua_pushnil(L);
        return 1;
    }
    std::vector<TSFoldRange> ranges = TreesitterFoldRanges(filetype, std::string(text, len));
    lua_createtable(L, static_cast<int>(ranges.size()), 0);
    for (size_t i = 0; i < ranges.size(); i++) {
        lua_createtable(L, 0, 2);
        lua_pushinteger(L, ranges[i].start_row + 1);
        lua_setfield(L, -2, "start_row");
        lua_pushinteger(L, ranges[i].end_row + 1);
        lua_setfield(L, -2, "end_row");
        lua_rawseti(L, -2, static_cast<int>(i + 1));
    }
    return 1;
}

// mep.ts_structure(filetype, text) -> array of {row, col, start_row,
// end_row, name, kind, depth} (row/col 1-indexed, matching mep.set_cursor's
// convention; start_row/end_row also 1-indexed for the same reason
// mep.ts_fold_ranges' is), in document order, or nil if `filetype` has no
// Treesitter structure query (treesitter_structure_queries.h's own curated
// language set -- narrower than TreesitterHasGrammar's, see that header's
// top comment). The caller (kBuiltinStructure's mep.structure_refresh,
// main.cpp) builds either a scratch-buffer outline or a sidebar section
// from this directly; `depth` is already nesting-resolved (TreesitterStructure's
// own containment-stack pass), so the Lua side never recomputes it.
// `start_row`/`end_row` together give the definition's real span, used by
// kBuiltinStructure's own "which item is the cursor in/near" tracking --
// `row` alone (the name token) isn't enough for containment since it's
// often not the first line of a multi-line signature.
/**
 * @brief Implements mep.ts_structure(filetype, text): runs the vendored Treesitter structure query (if any) over source text to build a document outline.
 * @param L Lua state; arg 1 is the filetype, arg 2 the source text.
 * @return Number of values pushed (1: array of {row, col, start_row, end_row, name, kind, depth} nodes in document order, or nil if no structure query exists for filetype).
 */
int l_ts_structure(lua_State *L) {
    const char *filetype = luaL_checkstring(L, 1);
    size_t len = 0;
    const char *text = luaL_checklstring(L, 2, &len);
    if (!TreesitterHasStructureQuery(filetype)) {
        lua_pushnil(L);
        return 1;
    }
    std::vector<TSStructureNode> nodes = TreesitterStructure(filetype, std::string(text, len));
    lua_createtable(L, static_cast<int>(nodes.size()), 0);
    for (size_t i = 0; i < nodes.size(); i++) {
        lua_createtable(L, 0, 7);
        lua_pushinteger(L, nodes[i].row + 1);
        lua_setfield(L, -2, "row");
        lua_pushinteger(L, nodes[i].col + 1);
        lua_setfield(L, -2, "col");
        lua_pushinteger(L, nodes[i].start_row + 1);
        lua_setfield(L, -2, "start_row");
        lua_pushinteger(L, nodes[i].end_row + 1);
        lua_setfield(L, -2, "end_row");
        lua_pushlstring(L, nodes[i].name.data(), nodes[i].name.size());
        lua_setfield(L, -2, "name");
        lua_pushlstring(L, nodes[i].kind.data(), nodes[i].kind.size());
        lua_setfield(L, -2, "kind");
        lua_pushinteger(L, nodes[i].depth);
        lua_setfield(L, -2, "depth");
        lua_rawseti(L, -2, static_cast<int>(i + 1));
    }
    return 1;
}

// mep.buffer_set_lines(buffer_id, lines, reset_undo?) (Part VI Phase 27).
/**
 * @brief Implements mep.buffer_set_lines(buffer_id, lines): replaces the entire contents of a (possibly background) buffer.
 * @param L Lua state; arg 1 is the buffer id, arg 2 an array of replacement line strings.
 * @return Number of values pushed (0).
 */
int l_buffer_set_lines(lua_State *L) {
    int buffer_id = static_cast<int>(luaL_checkinteger(L, 1));
    luaL_checktype(L, 2, LUA_TTABLE);
    std::vector<std::string> lines;
    lua_Integer n = static_cast<lua_Integer>(lua_rawlen(L, 2));
    for (lua_Integer i = 1; i <= n; i++) {
        lua_rawgeti(L, 2, i);
        lines.emplace_back(luaL_optstring(L, -1, ""));
        lua_pop(L, 1);
    }
    GetEditor(L)->SetBufferLinesForLua(buffer_id, lines, lua_toboolean(L, 3));
    return 0;
}

// mep.buffer_get_lines(buffer_id) -> array of a specific (possibly
// background) buffer's lines, or nil for an out-of-range id --
// mep.buffer_set_lines' read-side counterpart. kBuiltinFileTree's oil-style
// directory buffers are the first caller: their :w hook can fire for a
// buffer that isn't the active pane's (:wa), so mep.get_line won't do.
/**
 * @brief Implements mep.buffer_get_lines(buffer_id): returns a buffer's lines.
 * @param L Lua state; arg 1 is the buffer id.
 * @return Number of values pushed (1: the array of lines, or nil).
 */
int l_buffer_get_lines(lua_State *L) {
    int buffer_id = static_cast<int>(luaL_checkinteger(L, 1));
    Editor *ed = GetEditor(L);
    if (buffer_id < 0 || buffer_id >= ed->BufferCountForLua()) {
        lua_pushnil(L);
        return 1;
    }
    const std::vector<std::string> &lines = ed->GetBuffer(buffer_id).lines;
    lua_createtable(L, static_cast<int>(lines.size()), 0);
    for (size_t i = 0; i < lines.size(); i++) {
        lua_pushlstring(L, lines[i].data(), lines[i].size());
        lua_rawseti(L, -2, static_cast<int>(i) + 1);
    }
    return 1;
}

/**
 * @brief Implements mep.buffer_ns_clear(buffer_id, ns): clears every decoration under a namespace in a specific (possibly background) buffer.
 * @param L Lua state; arg 1 is the buffer id, arg 2 the namespace id.
 * @return Number of values pushed (0).
 */
int l_buffer_ns_clear(lua_State *L) {
    int buffer_id = static_cast<int>(luaL_checkinteger(L, 1));
    int ns = static_cast<int>(luaL_checkinteger(L, 2));
    GetEditor(L)->ClearNamespaceInBuffer(buffer_id, ns);
    return 0;
}

/**
 * @brief Implements mep.buffer_deco_add(buffer_id, ns, opts): adds a decoration to a specific (possibly background) buffer.
 * @param L Lua state; arg 1 is the buffer id, arg 2 the namespace id, arg 3 the decoration options table.
 * @return Number of values pushed (1: the new decoration's id).
 */
int l_buffer_deco_add(lua_State *L) {
    int buffer_id = static_cast<int>(luaL_checkinteger(L, 1));
    int ns = static_cast<int>(luaL_checkinteger(L, 2));
    luaL_checktype(L, 3, LUA_TTABLE);
    Decoration d = ReadDecorationTable(L, 3);
    lua_pushinteger(L, GetEditor(L)->AddDecorationToBuffer(buffer_id, ns, d));
    return 1;
}

// mep.buffer_new() -> buffer id, an empty buffer *not* switched to (Part
// VI Phase 27: a dedicated Run/REPL output buffer, created before the
// caller `:split`s a pane and `mep.buffer_switch`es it into view there).
/**
 * @brief Implements mep.buffer_new(): creates a new empty buffer without switching any pane to it.
 * @param L Lua state.
 * @return Number of values pushed (1: the new buffer's id).
 */
int l_buffer_new(lua_State *L) {
    lua_pushinteger(L, GetEditor(L)->CreateBufferForLua());
    return 1;
}

// mep.term_start(argv, opts) -> job id. Like mep.job_start, but spawns
// against a real PTY (Part VI Phase 27) instead of plain pipes -- opts
// may set `cwd`, `on_stdout_raw`, `on_exit`, same shape as job_start's
// opts otherwise.
/**
 * @brief Implements mep.term_start(argv, opts): spawns a subprocess against a real PTY (raw stdout only, no separate stderr stream) instead of plain pipes.
 * @param L Lua state; arg 1 is an array of argv strings, optional arg 2 a table with cwd/on_stdout_raw/on_exit.
 * @return Number of values pushed (1: the new job's id).
 */
int l_term_start(lua_State *L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    std::vector<std::string> argv;
    lua_Integer n = static_cast<lua_Integer>(lua_rawlen(L, 1));
    for (lua_Integer i = 1; i <= n; i++) {
        lua_rawgeti(L, 1, i);
        argv.emplace_back(luaL_checkstring(L, -1));
        lua_pop(L, 1);
    }
    std::string cwd;
    int on_stdout_raw_ref = LUA_NOREF, on_exit_ref = LUA_NOREF;
    if (lua_gettop(L) >= 2 && lua_istable(L, 2)) {
        lua_getfield(L, 2, "cwd");
        if (lua_isstring(L, -1)) cwd = lua_tostring(L, -1);
        lua_pop(L, 1);
        on_stdout_raw_ref = RefField(L, 2, "on_stdout_raw");
        on_exit_ref = RefField(L, 2, "on_exit");
    }
    LuaEnv *env = GetLuaEnv(L);
    JobManager::Callbacks cb;
    if (on_stdout_raw_ref != LUA_NOREF) {
        /**
         * @brief Forwards a raw chunk of the PTY's combined stdout/stderr output to the registered Lua on_stdout_raw callback.
         * @param chunk Raw bytes read from the PTY.
         */
        cb.on_stdout_raw = [env, on_stdout_raw_ref](const std::string &chunk) {
            env->CallRefWithString(on_stdout_raw_ref, chunk);
        };
    }
    /**
     * @brief Invokes the registered Lua on_exit callback with the job's exit code, then releases both callback refs.
     * @param code Process exit code.
     */
    cb.on_exit = [env, on_stdout_raw_ref, on_exit_ref](int code) {
        if (on_exit_ref != LUA_NOREF) env->CallRefWithInt(on_exit_ref, code);
        if (on_stdout_raw_ref != LUA_NOREF) env->UnrefFunction(on_stdout_raw_ref);
        if (on_exit_ref != LUA_NOREF) env->UnrefFunction(on_exit_ref);
    };
    int id = JobManager::Instance().Spawn(argv, cwd, std::move(cb), /*use_pty=*/true);
    lua_pushinteger(L, id);
    return 1;
}

/**
 * @brief Implements mep.term_resize(id, cols, rows): resizes a PTY-backed job's terminal dimensions.
 * @param L Lua state; arg 1 is the job id, arg 2 the column count, arg 3 the row count.
 * @return Number of values pushed (0).
 */
int l_term_resize(lua_State *L) {
    int id = static_cast<int>(luaL_checkinteger(L, 1));
    int cols = static_cast<int>(luaL_checkinteger(L, 2));
    int rows = static_cast<int>(luaL_checkinteger(L, 3));
    JobManager::Instance().ResizePty(id, cols, rows);
    return 0;
}

// mep.fold_create(start_row, end_row, closed, provider) -- rows 1-indexed.
/**
 * @brief Implements mep.fold_create(start_row, end_row, closed, provider): creates a fold over a line range.
 * @param L Lua state; arg 1 is the 1-indexed start row, arg 2 the 1-indexed end row, optional arg 3 the initial closed state (default true), optional arg 4 the provider name (default "manual").
 * @return Number of values pushed (0).
 */
int l_fold_create(lua_State *L) {
    int start_row = static_cast<int>(luaL_checkinteger(L, 1)) - 1;
    int end_row = static_cast<int>(luaL_checkinteger(L, 2)) - 1;
    bool closed = lua_isnoneornil(L, 3) ? true : lua_toboolean(L, 3);
    std::string provider = luaL_optstring(L, 4, "manual");
    GetEditor(L)->CreateFold(start_row, end_row, closed, provider);
    return 0;
}

/**
 * @brief Implements mep.fold_clear_provider(provider): removes every fold previously created under a given provider name.
 * @param L Lua state; arg 1 is the provider name.
 * @return Number of values pushed (0).
 */
int l_fold_clear_provider(lua_State *L) {
    const char *provider = luaL_checkstring(L, 1);
    GetEditor(L)->ClearFoldsFromProvider(provider);
    return 0;
}

/**
 * @brief Implements mep.fold_list(): the current buffer's folds, as a table of {start_row, end_row, closed, provider}.
 * @param L Lua state.
 * @return Number of values pushed (1: an array of fold tables, rows 1-indexed to match mep.fold_create).
 *
 * The read side of mep.fold_create, which had none: nothing could ask the
 * editor what it thinks is folded, which is exactly the question a "my
 * folds came back wrong" report needs answered (tools/fold_live_check.py
 * is built on it).
 */
int l_fold_list(lua_State *L) {
    const std::vector<Fold> &folds = GetEditor(L)->CurrentBufferFolds();
    lua_createtable(L, static_cast<int>(folds.size()), 0);
    for (size_t i = 0; i < folds.size(); i++) {
        lua_createtable(L, 0, 4);
        lua_pushinteger(L, folds[i].start_row + 1);
        lua_setfield(L, -2, "start_row");
        lua_pushinteger(L, folds[i].end_row + 1);
        lua_setfield(L, -2, "end_row");
        lua_pushboolean(L, folds[i].closed);
        lua_setfield(L, -2, "closed");
        lua_pushstring(L, folds[i].provider.c_str());
        lua_setfield(L, -2, "provider");
        lua_rawseti(L, -2, static_cast<int>(i) + 1);
    }
    return 1;
}

/**
 * @brief Implements mep.fold_toggle(): opens or closes the fold at the cursor.
 * @param L Lua state.
 * @return Number of values pushed (0).
 */
int l_fold_toggle(lua_State *L) {
    GetEditor(L)->ToggleFoldAtCursor();
    return 0;
}

// mep.buf_set_image_row(row, path) -- row 1-indexed, matching mep.deco_add/
// mep.fold_create's own convention. Registers `path` (already resolved by
// the caller, mep.org_image_scan in kBuiltinOrgImages) as the current
// buffer's inline-image target for `row`.
/**
 * @brief Implements mep.buf_set_image_row(row, path): registers an inline-image target for a line of the current buffer.
 * @param L Lua state; arg 1 is the 1-indexed row, arg 2 the already-resolved image path.
 * @return Number of values pushed (0).
 */
int l_buf_set_image_row(lua_State *L) {
    int row = static_cast<int>(luaL_checkinteger(L, 1)) - 1;
    const char *path = luaL_checkstring(L, 2);
    GetEditor(L)->SetOrgImageRow(row, path);
    return 0;
}

// mep.buf_clear_image_rows(): clears the current buffer's whole registry --
// mep.org_image_scan calls this before rescanning.
/**
 * @brief Implements mep.buf_clear_image_rows(): clears the current buffer's whole inline-image row registry.
 * @param L Lua state.
 * @return Number of values pushed (0).
 */
int l_buf_clear_image_rows(lua_State *L) {
    GetEditor(L)->ClearOrgImageRows();
    return 0;
}

// mep.org_images_toggle() -> new visibility (bool). Bound to <leader>oti
// via kBuiltinOrgImages' own mep.leader_map call.
/**
 * @brief Implements mep.org_images_toggle(): toggles inline org image rendering on/off.
 * @param L Lua state.
 * @return Number of values pushed (1: the new visibility state).
 */
int l_org_images_toggle(lua_State *L) {
    lua_pushboolean(L, GetEditor(L)->ToggleOrgImages());
    return 1;
}

// mep.org_image_invalidate(path): forces the next render of `path` (an
// already-resolved absolute path, mep_org_resolve_path) to reload from
// disk unconditionally, instead of trusting the mtime-based cache
// GetOrLoadOrgInlineImageTexture otherwise uses. Called by
// mep.org_babel_execute (kBuiltinOrgBabel) right after a :file block
// finishes -- see InvalidateOrgInlineImageTexture's own comment (main.cpp)
// for the race this closes.
/**
 * @brief Implements mep.org_image_invalidate(path): forces the next render of an inline org image to reload from disk, bypassing the mtime cache.
 * @param L Lua state; arg 1 is the already-resolved absolute image path.
 * @return Number of values pushed (0).
 */
int l_org_image_invalidate(lua_State *L) {
    const char *path = luaL_checkstring(L, 1);
    InvalidateOrgInlineImageTexture(path);
    return 0;
}

// mep.buf_set_latex_row(row, path, slots, end_row) -- row/end_row
// 1-indexed, same convention as mep.buf_set_image_row. `path` is a
// rendered fragment's PNG (already produced by mep_org_latex_render,
// kBuiltinOrgLatex); `slots` is that fragment's own display height in
// line-heights; `end_row` is the last raw source row the fragment's own
// text spanned (== row for a single-line fragment) -- see
// Buffer::OrgLatexRender.
/**
 * @brief Implements mep.buf_set_latex_row(row, path, slots, end_row): registers a rendered LaTeX fragment for a source-line span of the current buffer.
 * @param L Lua state; arg 1 is the 1-indexed row, arg 2 the rendered fragment's PNG path, arg 3 the fragment's display height in line-heights, arg 4 the 1-indexed last raw source row the fragment spans.
 * @return Number of values pushed (0).
 */
int l_buf_set_latex_row(lua_State *L) {
    int row = static_cast<int>(luaL_checkinteger(L, 1)) - 1;
    const char *path = luaL_checkstring(L, 2);
    int slots = static_cast<int>(luaL_checkinteger(L, 3));
    int end_row = static_cast<int>(luaL_checkinteger(L, 4)) - 1;
    GetEditor(L)->SetOrgLatexRow(row, path, slots, end_row);
    return 0;
}

// mep.buf_clear_latex_rows(): clears the current buffer's whole registry --
// mep.org_latex_scan calls this before rescanning (and when the toggle
// turns off, since -- unlike images -- a populated entry here implies a
// 'latex'-provider Fold is also hiding real source text; see
// Buffer::org_latex_rows' own comment).
/**
 * @brief Implements mep.buf_clear_latex_rows(): clears the current buffer's whole rendered-LaTeX row registry.
 * @param L Lua state.
 * @return Number of values pushed (0).
 */
int l_buf_clear_latex_rows(lua_State *L) {
    GetEditor(L)->ClearOrgLatexRows();
    return 0;
}

// mep.org_latex_toggle() -> new visibility (bool). Bound to <leader>otl via
// kBuiltinOrgLatex's own mep.leader_map call.
/**
 * @brief Implements mep.org_latex_toggle(): toggles inline org LaTeX rendering on/off.
 * @param L Lua state.
 * @return Number of values pushed (1: the new visibility state).
 */
int l_org_latex_toggle(lua_State *L) {
    lua_pushboolean(L, GetEditor(L)->ToggleOrgLatex());
    return 1;
}

// mep.org_block_cards_toggle() -> new visibility (bool). Bound to
// <leader>otb via kBuiltinOrgImages' own mep.leader_map call. Unlike the
// two toggles above there's no scan to (re)run on the way in -- the
// renderer parses the blocks itself, per frame (Editor::OrgBlockCards).
/**
 * @brief Implements mep.org_block_cards_toggle(): toggles org block-card rendering on/off.
 * @param L Lua state.
 * @return Number of values pushed (1: the new visibility state).
 */
int l_org_block_cards_toggle(lua_State *L) {
    lua_pushboolean(L, GetEditor(L)->ToggleOrgBlockCards());
    return 1;
}

// mep.org_block_cards_visible() -> bool.
/**
 * @brief Implements mep.org_block_cards_visible(): reports whether org block-card rendering is on.
 * @param L Lua state.
 * @return Number of values pushed (1: the current visibility state).
 */
int l_org_block_cards_visible(lua_State *L) {
    lua_pushboolean(L, GetEditor(L)->OrgBlockCardsVisible());
    return 1;
}

// mep.org_block_settings() -> opened (bool). <leader>os /
// `:MepOrgBlockSettings` -- opens the header-argument popup for the
// block the cursor is in, the same popup a card's gear button opens
// (Editor::OpenOrgBlockSettingsAtCursor, which toasts and returns false
// when the cursor isn't in a block that has any).
/**
 * @brief Implements mep.org_block_settings(): opens the block settings popup at the cursor.
 * @param L Lua state.
 * @return Number of values pushed (1: whether the popup opened).
 */
int l_org_block_settings(lua_State *L) {
    lua_pushboolean(L, GetEditor(L)->OpenOrgBlockSettingsAtCursor());
    return 1;
}

// mep.org_lsp_status_toggle() -> new visibility (bool). <leader>ots --
// whether a `#+begin_src` card carries the language-server status line
// along its bottom edge.
/**
 * @brief Implements mep.org_lsp_status_toggle(): toggles org src-block LSP status rendering on/off.
 * @param L Lua state.
 * @return Number of values pushed (1: the new visibility state).
 */
int l_org_lsp_status_toggle(lua_State *L) {
    lua_pushboolean(L, GetEditor(L)->ToggleOrgLspStatus());
    return 1;
}

// mep.org_lsp_status_visible() -> bool. Read by mep.org_lsp_status_scan
// itself, which clears the registry and returns while this is off rather
// than keeping a polyglot-state poll running for something nothing draws.
/**
 * @brief Implements mep.org_lsp_status_visible(): reports whether org src-block LSP status rendering is on.
 * @param L Lua state.
 * @return Number of values pushed (1: the current visibility state).
 */
int l_org_lsp_status_visible(lua_State *L) {
    lua_pushboolean(L, GetEditor(L)->OrgLspStatusVisible());
    return 1;
}

// mep.buf_set_org_lsp_status(row, opts) -- `row` is the block's
// 1-indexed `#+begin_src` line (the same 1-indexed convention every other
// mep.buf_* registration function uses); `opts` is
// {state=, lang=, server=, errors=, warnings=, hints=}, with `state` one
// of the names OrgLspStateFromName understands. Called once per block by
// mep.org_lsp_status_scan (kBuiltinOrgPolyglot).
/**
 * @brief Implements mep.buf_set_org_lsp_status(row, opts): registers one org src block's language-server status.
 * @param L Lua state; arg 1 is the 1-indexed `#+begin_src` row, arg 2 the status table.
 * @return Number of values pushed (0).
 */
int l_buf_set_org_lsp_status(lua_State *L) {
    const int row = static_cast<int>(luaL_checkinteger(L, 1)) - 1;
    luaL_checktype(L, 2, LUA_TTABLE);
    OrgLspStatus status;
    /**
     * @brief Reads one string field out of the opts table at stack index 2.
     * @param key The field name.
     * @return The field's value, or "" when it is absent or not a string.
     */
    auto str_field = [&](const char *key) {
        lua_getfield(L, 2, key);
        std::string out;
        if (lua_isstring(L, -1) != 0) out = lua_tostring(L, -1);
        lua_pop(L, 1);
        return out;
    };
    /**
     * @brief Reads one non-negative integer field out of the opts table at stack index 2.
     * @param key The field name.
     * @return The field's value clamped at 0, or 0 when it is absent.
     */
    auto int_field = [&](const char *key) {
        lua_getfield(L, 2, key);
        const int out = lua_isnumber(L, -1) != 0 ? static_cast<int>(lua_tointeger(L, -1)) : 0;
        lua_pop(L, 1);
        return std::max(0, out);
    };
    status.state = OrgLspStateFromName(str_field("state"));
    status.lang = str_field("lang");
    status.server = str_field("server");
    status.errors = int_field("errors");
    status.warnings = int_field("warnings");
    status.hints = int_field("hints");
    GetEditor(L)->SetOrgLspStatusRow(row, status);
    return 0;
}

// mep.buf_clear_org_lsp_status() -- mep.org_lsp_status_scan calls this
// before refilling, and instead of refilling while the toggle is off, so
// a block that stopped existing leaves nothing stale behind.
/**
 * @brief Implements mep.buf_clear_org_lsp_status(): clears the current buffer's org src-block LSP status registry.
 * @param L Lua state.
 * @return Number of values pushed (0).
 */
int l_buf_clear_org_lsp_status(lua_State *L) {
    GetEditor(L)->ClearOrgLspStatusRows();
    return 0;
}

// mep.org_latex_visible() -> bool. Lua-side readable state (unlike
// OrgImagesVisible(), org_latex_scan itself needs to consult this -- see
// Buffer::org_latex_rows' own comment for why the two toggles' scan
// functions differ here).
/**
 * @brief Implements mep.org_latex_visible(): reports whether inline org LaTeX rendering is currently on.
 * @param L Lua state.
 * @return Number of values pushed (1: the current visibility state).
 */
int l_org_latex_visible(lua_State *L) {
    lua_pushboolean(L, GetEditor(L)->OrgLatexVisible());
    return 1;
}

// mep.buf_add_latex_inline(row, col_start, col_end, path[, first_row,
// last_row[, variant, body]]) -- same 1-indexed/exclusive-col_end convention as
// mep.deco_add's opts table. Appends one inline-math span
// (Buffer::OrgLatexInlineSpan) for `row`; called once per match by
// mep_org_latex_register_inline (kBuiltinOrgLatex). first_row/last_row
// (1-indexed) are the whole fragment's rows, for one that wraps.
/**
 * @brief Implements mep.buf_add_latex_inline(row, col_start, col_end, path[, first_row, last_row]): appends one inline-math span for a line of the current buffer.
 * @param L Lua state; arg 1 is the 1-indexed row, arg 2 the 1-indexed start column, arg 3 the 1-indexed exclusive end column, arg 4 the rendered fragment's path, optional args 5/6 the fragment's first/last 1-indexed rows.
 * @return Number of values pushed (0).
 */
int l_buf_add_latex_inline(lua_State *L) {
    int row = static_cast<int>(luaL_checkinteger(L, 1)) - 1;
    int col_start = static_cast<int>(luaL_checkinteger(L, 2)) - 1;
    int col_end = static_cast<int>(luaL_checkinteger(L, 3)) - 1;
    const char *path = luaL_checkstring(L, 4);
    int first_row = static_cast<int>(luaL_optinteger(L, 5, 0)) - 1;
    int last_row = static_cast<int>(luaL_optinteger(L, 6, 0)) - 1;
    // Optional 7/8: the render variant and the fragment's source, which
    // the span is recorded as the render of (Editor::OrgLatexScanDelta).
    size_t identity = 0;
    if (lua_isstring(L, 7) && lua_isstring(L, 8)) identity = Editor::OrgLatexFragmentIdentity(lua_tostring(L, 7), lua_tostring(L, 8));
    GetEditor(L)->AddOrgLatexInlineSpan(row, col_start, col_end, path, first_row, last_row, identity);
    return 0;
}

// mep.buf_latex_inline_list() -> the current buffer's inline-maths spans,
// {row=, col_start=, col_end=, path=, first_row=, last_row=} (1-indexed,
// col_end exclusive, as mep.buf_add_latex_inline takes them), by row then
// column: the read side of the registry, for checking what the
// incremental scan kept (tools/latex_scan_live_check.py).
/**
 * @brief Implements mep.buf_latex_inline_list(): lists the current buffer's registered inline-math spans.
 * @param L Lua state.
 * @return Number of values pushed (1: the array of spans, ordered by row then column).
 */
int l_buf_latex_inline_list(lua_State *L) {
    std::vector<std::pair<int, const Buffer::OrgLatexInlineSpan *>> all;
    for (const auto &[row, spans] : GetEditor(L)->CurrentBuffer().org_latex_inline)
        for (const Buffer::OrgLatexInlineSpan &sp : spans) all.emplace_back(row, &sp);
    std::sort(all.begin(), all.end(), [](const auto &a, const auto &b) {
        return a.first != b.first ? a.first < b.first : a.second->col_start < b.second->col_start;
    });
    lua_createtable(L, static_cast<int>(all.size()), 0);
    for (size_t i = 0; i < all.size(); i++) {
        const Buffer::OrgLatexInlineSpan &sp = *all[i].second;
        lua_createtable(L, 0, 6);
        lua_pushinteger(L, all[i].first + 1);
        lua_setfield(L, -2, "row");
        lua_pushinteger(L, sp.col_start + 1);
        lua_setfield(L, -2, "col_start");
        lua_pushinteger(L, sp.col_end + 1);
        lua_setfield(L, -2, "col_end");
        lua_pushlstring(L, sp.path.data(), sp.path.size());
        lua_setfield(L, -2, "path");
        lua_pushinteger(L, (sp.first_row < 0 ? all[i].first : sp.first_row) + 1);
        lua_setfield(L, -2, "first_row");
        lua_pushinteger(L, (sp.last_row < 0 ? all[i].first : sp.last_row) + 1);
        lua_setfield(L, -2, "last_row");
        lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
    }
    return 1;
}

// mep.buf_clear_latex_inline(): clears the current buffer's whole inline-span
// registry -- mep.org_latex_scan calls this before rescanning (and when the
// toggle turns off; see Buffer::org_latex_inline's own comment for why that
// matters here even more than it does for buf_clear_latex_rows).
/**
 * @brief Implements mep.buf_clear_latex_inline(): clears the current buffer's whole inline-LaTeX span registry.
 * @param L Lua state.
 * @return Number of values pushed (0).
 */
int l_buf_clear_latex_inline(lua_State *L) {
    GetEditor(L)->ClearOrgLatexInlineSpans();
    return 0;
}

// mep.buf_set_latex_preview(first_row, last_row, col[, path | opts]) -- the
// math preview popup's fragment (Buffer::org_latex_preview), 1-indexed rows
// and column; without `path` the render already set is kept (the fragment
// moved, or its newest state is still compiling). `opts` = {path=,
// path_tex=, tex=}: the render, the source it came from, and the
// fragment's current source (the popup lays that out itself until a
// render of it lands).
/**
 * @brief Implements mep.buf_set_latex_preview(first_row, last_row, col[, path]): sets the current buffer's math preview popup fragment.
 * @param L Lua state; args 1/2 the fragment's 1-indexed first/last rows, arg 3 its 1-indexed column, optional arg 4 the rendered PNG path.
 * @return Number of values pushed (0).
 */
int l_buf_set_latex_preview(lua_State *L) {
    int first_row = static_cast<int>(luaL_checkinteger(L, 1)) - 1;
    int last_row = static_cast<int>(luaL_checkinteger(L, 2)) - 1;
    int col = static_cast<int>(luaL_checkinteger(L, 3)) - 1;
    if (lua_istable(L, 4)) {
        // {path=, path_tex=, tex=}: each optional, absent ones kept.
        auto field = [&](const char *name, std::string *out) {
            lua_getfield(L, 4, name);
            const bool has = lua_isstring(L, -1) != 0;
            if (has) *out = lua_tostring(L, -1);
            lua_pop(L, 1);
            return has;
        };
        std::string path, path_tex, tex;
        const bool has_path = field("path", &path), has_path_tex = field("path_tex", &path_tex), has_tex = field("tex", &tex);
        GetEditor(L)->SetOrgLatexPreview(first_row, last_row, col, has_path ? &path : nullptr,
                                         has_path_tex ? &path_tex : nullptr, has_tex ? &tex : nullptr);
    } else if (lua_isstring(L, 4)) {
        const std::string path = lua_tostring(L, 4);
        GetEditor(L)->SetOrgLatexPreview(first_row, last_row, col, &path);
    } else {
        GetEditor(L)->SetOrgLatexPreview(first_row, last_row, col, nullptr);
    }
    return 0;
}

// mep.buf_clear_latex_preview(): the cursor is in no fragment any more.
/**
 * @brief Implements mep.buf_clear_latex_preview(): clears the current buffer's math preview popup fragment.
 * @param L Lua state.
 * @return Number of values pushed (0).
 */
int l_buf_clear_latex_preview(lua_State *L) {
    GetEditor(L)->ClearOrgLatexPreview();
    return 0;
}

// mep.font_size() -> the current editor pixel font size (g_font_size,
// main.cpp -- Ctrl+=/Ctrl+- adjust it). kBuiltinOrgLatex uses this to pick
// a rasterization DPI that keeps a rendered fragment's glyphs visually
// close to surrounding buffer text, and to replicate LineHeight()'s own
// `font_size + 6` formula for its own slot-count math (editor.cpp has no
// pixel/font-metric knowledge of its own to do this instead).
/**
 * @brief Implements mep.font_size(): returns the current editor pixel font size.
 * @param L Lua state.
 * @return Number of values pushed (1: the font size in pixels).
 */
int l_font_size(lua_State *L) {
    // With a number, a setter: the interface zoom Ctrl+Shift+=/- drives,
    // so the Settings panel can show and change it as a row rather than
    // it only being reachable by keystroke. SetFontSizePx clamps to the
    // build's own limits and schedules the font re-bake, so there is
    // nothing to validate here.
    if (lua_gettop(L) >= 1 && lua_isnumber(L, 1)) {
        SetFontSizePx(static_cast<float>(lua_tonumber(L, 1)));
    }
    lua_pushnumber(L, static_cast<double>(GetFontSizePx()));
    return 1;
}

// mep.image_size(path) -> width, height (integers) or nil if `path` isn't a
// readable PNG. Parses just the PNG signature + IHDR chunk (bytes 16-23),
// not a full decode -- plenty for mep_org_latex_render (kBuiltinOrgLatex) to
// turn a just-rendered fragment's pixel height into a slot count without
// pulling in a real image decoder or touching the GPU texture cache
// (GetOrLoadOrgInlineImageTexture) a frame before DrawPane otherwise would.
/**
 * @brief Implements mep.image_size(path): reads a PNG's pixel dimensions from just its signature + IHDR chunk, without a full decode.
 * @param L Lua state; arg 1 is the filesystem path to a PNG file.
 * @return Number of values pushed (2: width and height, or 0 if the file isn't a readable PNG).
 */
int l_image_size(lua_State *L) {
    const char *path = luaL_checkstring(L, 1);
    std::ifstream f(path, std::ios::binary);
    unsigned char header[24];
    if (!f || !f.read(reinterpret_cast<char *>(header), sizeof(header))) return 0;
    static const unsigned char kPngSig[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n'};
    if (std::memcmp(header, kPngSig, sizeof(kPngSig)) != 0) return 0;
    /**
     * @brief Reads a big-endian 32-bit integer out of the PNG header at a given byte offset.
     * @param off Byte offset into `header` to read from.
     * @return The 4 bytes at `off` interpreted as a big-endian uint32_t.
     */
    auto be32 = [&](int off) {
        return (static_cast<uint32_t>(header[off]) << 24) | (static_cast<uint32_t>(header[off + 1]) << 16) |
               (static_cast<uint32_t>(header[off + 2]) << 8) | static_cast<uint32_t>(header[off + 3]);
    };
    lua_pushinteger(L, static_cast<lua_Integer>(be32(16)));
    lua_pushinteger(L, static_cast<lua_Integer>(be32(20)));
    return 2;
}

// mep.image_set_nav(buffer_id, prev_fn?, next_fn?): configures an image
// buffer's "<"/">" nav-header (Editor::SetImageNav/ImageSession::
// nav_prev_ref/nav_next_ref, DrawPane's image branch, main.cpp) -- omit or
// pass nil for either to clear it. See kBuiltinLanguageUiR's merged Plot
// pane for the intended use: every time it points an image pane at a
// different figure file, it re-applies these two callbacks to the
// (possibly new) buffer id.
/**
 * @brief Implements mep.image_set_nav(buffer_id, prev_fn?, next_fn?): sets or clears an image
 * buffer's "<"/">" nav-header click callbacks.
 * @param L Lua state; arg 1 is the image buffer id, optional args 2/3 are the prev/next callbacks (nil clears).
 * @return Number of values pushed (0).
 */
int l_image_set_nav(lua_State *L) {
    int buffer_id = static_cast<int>(luaL_checkinteger(L, 1));
    int prev_ref = 0, next_ref = 0;
    if (!lua_isnoneornil(L, 2)) {
        lua_pushvalue(L, 2);
        prev_ref = luaL_ref(L, LUA_REGISTRYINDEX);
    }
    if (!lua_isnoneornil(L, 3)) {
        lua_pushvalue(L, 3);
        next_ref = luaL_ref(L, LUA_REGISTRYINDEX);
    }
    GetEditor(L)->SetImageNav(buffer_id, prev_ref, next_ref);
    return 0;
}

// mep.image_set_return(buffer_id, fn?): configures an image buffer's
// Shift+I callback (Editor::SetImageReturn/ImageSession::return_ref) --
// omit or pass nil to clear it. kBuiltinFileTree's image-viewer toggle is
// the first caller, pairing this with its own mep.buffer_set_on_image_toggle
// on the tree buffer so Shift+I switches between the two. Same re-apply-on-
// every-reopen need as mep.image_set_nav above.
/**
 * @brief Implements mep.image_set_return(buffer_id, fn?): sets or clears an image buffer's
 * Shift+I callback.
 * @param L Lua state; arg 1 is the image buffer id, optional arg 2 is the callback (nil clears).
 * @return Number of values pushed (0).
 */
int l_image_set_return(lua_State *L) {
    int buffer_id = static_cast<int>(luaL_checkinteger(L, 1));
    int ref = 0;
    if (!lua_isnoneornil(L, 2)) {
        lua_pushvalue(L, 2);
        ref = luaL_ref(L, LUA_REGISTRYINDEX);
    }
    GetEditor(L)->SetImageReturn(buffer_id, ref);
    return 0;
}

// mep.image_set_theme(buffer_id, theme_colors): sets an image buffer's
// default theme_colors state (Editor::SetImageTheme/ImageSession::
// theme_colors, DrawPane's image branch, main.cpp) -- Ctrl-R still toggles
// it interactively from there same as a PDF/HTML pane; this just sets
// where it starts. See ImageSession::theme_colors' own comment for why
// this defaults false and is opt-in per buffer, unlike PdfSession/
// HtmlSession's own theme_colors.
/**
 * @brief Implements mep.image_set_theme(buffer_id, theme_colors): sets an image buffer's
 * default theme_colors state.
 * @param L Lua state; arg 1 is the image buffer id, arg 2 the state to set.
 * @return Number of values pushed (0).
 */
int l_image_set_theme(lua_State *L) {
    int buffer_id = static_cast<int>(luaL_checkinteger(L, 1));
    bool theme_colors = lua_toboolean(L, 2);
    GetEditor(L)->SetImageTheme(buffer_id, theme_colors);
    return 0;
}

// mep.image_get_theme(buffer_id) -> bool|nil: returns the current Ctrl-R
// viewing mode for an image buffer, or nil for a non-image buffer. Navigation
// UIs use this before mep.open changes the active image buffer so they can
// preserve the user's chosen viewing mode on the replacement image.
/**
 * @brief Implements mep.image_get_theme(buffer_id): gets an image buffer's current theme-colors state.
 * @param L Lua state; arg 1 is the image buffer id.
 * @return One value: boolean for an image buffer, otherwise nil.
 */
int l_image_get_theme(lua_State *L) {
    int buffer_id = static_cast<int>(luaL_checkinteger(L, 1));
    bool theme_colors = false;
    if (GetEditor(L)->GetImageTheme(buffer_id, theme_colors)) lua_pushboolean(L, theme_colors);
    else lua_pushnil(L);
    return 1;
}

std::vector<PickerHlSpan> ReadPreviewSpans(lua_State *L, int idx);  // defined below, with mep.sidebar_set_preview

// mep.sidebar_create(title, position, size) -> id.
/**
 * @brief Implements mep.sidebar_create(title, position, size, tab_group): creates a new sidebar panel.
 * @param L Lua state; arg 1 is the sidebar title, optional arg 2 the dock position (default "right"), optional arg 3 the size in columns (default 34), optional arg 4 a tab_group string merging it with every other open sidebar sharing that string (and position) into one tabbed stack slot.
 * @return Number of values pushed (1: the new sidebar's id).
 */
int l_sidebar_create(lua_State *L) {
    const char *title = luaL_checkstring(L, 1);
    const char *position = luaL_optstring(L, 2, "right");
    int size = static_cast<int>(luaL_optinteger(L, 3, 34));
    const char *tab_group = luaL_optstring(L, 4, "");
    lua_pushinteger(L, GetEditor(L)->CreateSidebar(title, position, size, tab_group));
    return 1;
}

// mep.sidebar_set_sections(id, sections): sections is an array of
// {id=, title=, collapsed=, widgets={{id=,text=,icon=,hl=,tooltip=,on_click=fn,spans={{col_start=,col_end=,hl=},...},image=path,image_rows=n},...}}.
/**
 * @brief Implements mep.sidebar_set_sections(id, sections): replaces a sidebar's whole content with a new set of collapsible sections of widgets.
 * @param L Lua state; arg 1 is the sidebar id, arg 2 an array of section tables (each with id/title/collapsed/widgets).
 * @return Number of values pushed (0).
 */
int l_sidebar_set_sections(lua_State *L) {
    int id = static_cast<int>(luaL_checkinteger(L, 1));
    luaL_checktype(L, 2, LUA_TTABLE);
    std::vector<SidebarSection> sections;
    lua_Integer n = static_cast<lua_Integer>(lua_rawlen(L, 2));
    for (lua_Integer i = 1; i <= n; i++) {
        lua_rawgeti(L, 2, i);
        luaL_checktype(L, -1, LUA_TTABLE);
        SidebarSection sec;
        lua_getfield(L, -1, "id");
        if (lua_isstring(L, -1)) sec.id = lua_tostring(L, -1);
        lua_pop(L, 1);
        lua_getfield(L, -1, "title");
        if (lua_isstring(L, -1)) sec.title = lua_tostring(L, -1);
        lua_pop(L, 1);
        lua_getfield(L, -1, "collapsed");
        sec.collapsed = lua_toboolean(L, -1);
        lua_pop(L, 1);
        lua_getfield(L, -1, "widgets");
        if (lua_istable(L, -1)) {
            lua_Integer wn = static_cast<lua_Integer>(lua_rawlen(L, -1));
            for (lua_Integer j = 1; j <= wn; j++) {
                lua_rawgeti(L, -1, j);
                luaL_checktype(L, -1, LUA_TTABLE);
                SidebarWidget w;
                lua_getfield(L, -1, "id");
                if (lua_isstring(L, -1)) w.id = lua_tostring(L, -1);
                lua_pop(L, 1);
                lua_getfield(L, -1, "text");
                if (lua_isstring(L, -1)) w.text = lua_tostring(L, -1);
                lua_pop(L, 1);
                lua_getfield(L, -1, "icon");
                if (lua_isstring(L, -1)) w.icon = lua_tostring(L, -1);
                lua_pop(L, 1);
                lua_getfield(L, -1, "hl");
                if (lua_isstring(L, -1)) w.hl = lua_tostring(L, -1);
                lua_pop(L, 1);
                lua_getfield(L, -1, "tooltip");
                if (lua_isstring(L, -1)) w.tooltip = lua_tostring(L, -1);
                lua_pop(L, 1);
                lua_getfield(L, -1, "current");
                w.current = lua_toboolean(L, -1);
                lua_pop(L, 1);
                lua_getfield(L, -1, "wrap");
                w.wrap = lua_toboolean(L, -1);
                lua_pop(L, 1);
                lua_getfield(L, -1, "wrap_indent");
                if (lua_isinteger(L, -1)) w.wrap_indent = static_cast<int>(lua_tointeger(L, -1));
                lua_pop(L, 1);
                lua_getfield(L, -1, "trailing_icon");
                if (lua_isstring(L, -1)) w.trailing_icon = lua_tostring(L, -1);
                lua_pop(L, 1);
                // `drag_buffer` (SidebarWidget::drag_buffer_id): the
                // already-open buffer this row stands for, making the row
                // draggable onto a pane even when it names no file --
                // mep.sidebar_set_sections' only field that is a buffer
                // id rather than presentation.
                lua_getfield(L, -1, "drag_buffer");
                if (lua_isnumber(L, -1)) w.drag_buffer_id = static_cast<int>(lua_tointeger(L, -1));
                lua_pop(L, 1);
                w.trailing_on_click_ref = RefField(L, -1, "trailing_on_click");
                w.on_click_ref = RefField(L, -1, "on_click");
                // Optional `spans` (SidebarWidget::spans): mep.ts_captures'
                // own {col_start=, col_end=, hl=} shape, 1-indexed and
                // col_end-exclusive, read by the same helper the popout
                // preview's spans go through (`row` is read too but unused).
                lua_getfield(L, -1, "spans");
                w.spans = ReadPreviewSpans(L, lua_gettop(L));
                lua_pop(L, 1);
                lua_getfield(L, -1, "image");
                if (lua_isstring(L, -1)) w.image = lua_tostring(L, -1);
                lua_pop(L, 1);
                lua_getfield(L, -1, "image_rows");
                if (lua_isinteger(L, -1)) w.image_rows = std::max(1, static_cast<int>(lua_tointeger(L, -1)));
                lua_pop(L, 1);
                lua_pop(L, 1);  // the widget table itself
                sec.widgets.push_back(std::move(w));
            }
        }
        lua_pop(L, 1);  // "widgets" field
        lua_pop(L, 1);  // the section table itself
        sections.push_back(std::move(sec));
    }
    GetEditor(L)->SetSidebarSections(id, std::move(sections));
    return 0;
}

// mep.sidebar_set_double_click(id, enabled): makes this sidebar's rows
// need a *double* click to activate when it's hosted in a pane
// (mep.sidebar_open_pane), a single one only moving the row cursor --
// the behavior a docked sidebar's rows already have. Opt-in per sidebar;
// see SidebarInstance::activate_on_double_click (editor.h) for why it
// isn't simply the default everywhere.
/**
 * @brief Implements mep.sidebar_set_double_click(id, enabled): requires a double click to activate this sidebar's pane-hosted rows.
 * @param L Lua state; arg 1 is the sidebar id, arg 2 whether to require a double click.
 * @return Number of values pushed (0).
 */
int l_sidebar_set_double_click(lua_State *L) {
    int id = static_cast<int>(luaL_checkinteger(L, 1));
    GetEditor(L)->SetSidebarDoubleClickActivate(id, lua_toboolean(L, 2) != 0);
    return 0;
}

/**
 * @brief Implements mep.sidebar_open(id [, focus]): opens a sidebar, optionally moving focus into it.
 * @param L Lua state; arg 1 is the sidebar id, optional arg 2 whether to focus it (default true).
 * @return Number of values pushed (0).
 */
int l_sidebar_open(lua_State *L) {
    int id = static_cast<int>(luaL_checkinteger(L, 1));
    bool focus = lua_gettop(L) < 2 || lua_toboolean(L, 2);
    GetEditor(L)->OpenSidebar(id, focus);
    return 0;
}

// mep.sidebar_open_pane([id]): opens a sidebar's content as an ordinary
// tabbed buffer in the focused pane, the way mep.open/mep.pane_open opens
// a file -- so a sidebar can be split/moved/tab-cycled/merged with mod1's
// usual pane chords instead of staying docked to a screen edge. See
// SidebarInstance::tab_group's own comment (editor.h) and
// Mode::SidebarPane for the alternative this largely superseded for
// kBuiltinLanguageUiR's own Plot/Data/Help/Objects/Packages/History. With
// `id` omitted (or 0), same "whichever sidebar has focus" default as
// mep.sidebar_popout_toggle -- what mod1+o (kDefaultMod1Bindings) calls, so
// every sidebar (left- or right-docked) gets this without needing its own
// bespoke _open_pane wrapper like kBuiltinGit's mep.git_open_pane.
/**
 * @brief Implements mep.sidebar_open_pane([id]): opens a sidebar's content as a tabbed buffer in
 * the focused pane.
 * @param L Lua state; optional arg 1 is the sidebar id (default: whichever sidebar has focus).
 * @return Number of values pushed (0).
 */
int l_sidebar_open_pane(lua_State *L) {
    GetEditor(L)->SidebarOpenPane(static_cast<int>(luaL_optinteger(L, 1, 0)));
    return 0;
}

/**
 * @brief Implements mep.sidebar_close(id): closes a sidebar.
 * @param L Lua state; arg 1 is the sidebar id.
 * @return Number of values pushed (0).
 */
int l_sidebar_close(lua_State *L) {
    GetEditor(L)->CloseSidebar(static_cast<int>(luaL_checkinteger(L, 1)));
    return 0;
}

/**
 * @brief Implements mep.sidebar_toggle(id [, focus]): opens a sidebar if closed, closes it if open.
 * @param L Lua state; arg 1 is the sidebar id, optional arg 2 whether to focus it when opening (default true).
 * @return Number of values pushed (0).
 */
int l_sidebar_toggle(lua_State *L) {
    int id = static_cast<int>(luaL_checkinteger(L, 1));
    bool focus = lua_gettop(L) < 2 || lua_toboolean(L, 2);
    GetEditor(L)->ToggleSidebar(id, focus);
    return 0;
}

/**
 * @brief Implements mep.sidebar_for_buffer(buffer_id): the id of the sidebar a pane-hosted sidebar buffer shows, or nil.
 * @param L Lua state; arg 1 is the buffer id.
 * @return Number of values pushed (1).
 */
int l_sidebar_for_buffer(lua_State *L) {
    int id = GetEditor(L)->SidebarIdForPaneBuffer(static_cast<int>(luaL_checkinteger(L, 1)));
    if (id == 0) lua_pushnil(L);
    else lua_pushinteger(L, id);
    return 1;
}

/**
 * @brief Implements mep.buffer_on_screen(buffer_id): whether some pane in the active tab shows the buffer.
 * @param L Lua state; arg 1 is the buffer id.
 * @return Number of values pushed (1, a boolean).
 */
int l_buffer_on_screen(lua_State *L) {
    lua_pushboolean(L, GetEditor(L)->IsBufferOnScreen(static_cast<int>(luaL_checkinteger(L, 1))));
    return 1;
}

/**
 * @brief Implements mep.sidebar_is_open(id): reports whether a sidebar is currently open.
 * @param L Lua state; arg 1 is the sidebar id.
 * @return Number of values pushed (1: true if open).
 */
int l_sidebar_is_open(lua_State *L) {
    lua_pushboolean(L, GetEditor(L)->IsSidebarOpen(static_cast<int>(luaL_checkinteger(L, 1))));
    return 1;
}

// mep.sidebar_set_on_key(id, fn): fn(char) for any key HandleSidebarInput
// doesn't already reserve (Phase 15's file tree uses this for create/
// rename/delete/refresh/toggle-hidden).
/**
 * @brief Implements mep.sidebar_set_on_key(id, fn): registers a callback for keys the sidebar's own input handler doesn't already reserve.
 * @param L Lua state; arg 1 is the sidebar id, arg 2 the callback function, invoked with the pressed character.
 * @return Number of values pushed (0).
 */
int l_sidebar_set_on_key(lua_State *L) {
    int id = static_cast<int>(luaL_checkinteger(L, 1));
    luaL_checktype(L, 2, LUA_TFUNCTION);
    lua_pushvalue(L, 2);
    int ref = luaL_ref(L, LUA_REGISTRYINDEX);
    GetEditor(L)->SetSidebarOnKey(id, ref);
    return 0;
}

// mep.sidebar_set_help(id, {{key, description}, ...}): the sidebar-specific
// keys its `?` view lists (above the navigation keys every sidebar shares).
// An entry with an empty key is drawn as a sub-heading. Replaces any
// previous list -- a tabbed sidebar re-sets it per view.
/**
 * @brief Implements mep.sidebar_set_help(id, entries): sets the key bindings a sidebar's `?` help view lists.
 * @param L Lua state; arg 1 is the sidebar id, arg 2 an array of {key, description} pairs.
 * @return Number of values pushed (0).
 */
int l_sidebar_set_help(lua_State *L) {
    int id = static_cast<int>(luaL_checkinteger(L, 1));
    luaL_checktype(L, 2, LUA_TTABLE);
    std::vector<std::pair<std::string, std::string>> keys;
    const lua_Integer n = static_cast<lua_Integer>(lua_rawlen(L, 2));
    for (lua_Integer i = 1; i <= n; i++) {
        lua_rawgeti(L, 2, i);
        if (lua_istable(L, -1)) {
            lua_rawgeti(L, -1, 1);
            lua_rawgeti(L, -2, 2);
            const char *key = lua_tostring(L, -2);
            const char *desc = lua_tostring(L, -1);
            keys.emplace_back(key ? key : "", desc ? desc : "");
            lua_pop(L, 2);
        }
        lua_pop(L, 1);
    }
    GetEditor(L)->SetSidebarHelp(id, std::move(keys));
    return 0;
}

/**
 * @brief Implements mep.sidebar_toggle_help(id): flips a sidebar between its rows and its `?` key-binding view.
 * @param L Lua state; arg 1 is the sidebar id.
 * @return Number of values pushed (0).
 */
int l_sidebar_toggle_help(lua_State *L) {
    GetEditor(L)->ToggleSidebarHelp(static_cast<int>(luaL_checkinteger(L, 1)));
    return 0;
}

/**
 * @brief Implements mep.sidebar_help_open(id): whether a sidebar is showing its `?` key-binding view.
 * @param L Lua state; arg 1 is the sidebar id.
 * @return Number of values pushed (1, a boolean).
 */
int l_sidebar_help_open(lua_State *L) {
    lua_pushboolean(L, GetEditor(L)->SidebarHelpOpen(static_cast<int>(luaL_checkinteger(L, 1))));
    return 1;
}

// mep.sidebar_set_tabs(id, {name, ...}, active?): gives sidebar `id` a tab
// strip (SidebarInstance::tabs) -- one view name per entry, `active` the
// 1-based one to start on (default 1). Tab/Shift-Tab while focused, a
// click on a name, or mep.sidebar_set_active_tab switch; each fires the
// mep.sidebar_set_on_tab callback with the new 1-based index, which is
// where the consumer re-renders its sections for that view.
/**
 * @brief Implements mep.sidebar_set_tabs(id, names, active?): sets a sidebar's tab strip.
 * @param L Lua state; arg 1 sidebar id, arg 2 array of tab names, optional arg 3 the 1-based active tab.
 * @return Number of values pushed (0).
 */
int l_sidebar_set_tabs(lua_State *L) {
    int id = static_cast<int>(luaL_checkinteger(L, 1));
    luaL_checktype(L, 2, LUA_TTABLE);
    std::vector<std::string> tabs;
    lua_Integer n = static_cast<lua_Integer>(lua_rawlen(L, 2));
    for (lua_Integer i = 1; i <= n; i++) {
        lua_rawgeti(L, 2, i);
        tabs.emplace_back(luaL_optstring(L, -1, ""));
        lua_pop(L, 1);
    }
    int active = static_cast<int>(luaL_optinteger(L, 3, 1)) - 1;
    GetEditor(L)->SetSidebarTabs(id, std::move(tabs), active);
    return 0;
}

/**
 * @brief Implements mep.sidebar_set_on_tab(id, fn): fn(index) runs whenever the sidebar's active tab changes (1-based).
 * @param L Lua state; arg 1 sidebar id, arg 2 the callback.
 * @return Number of values pushed (0).
 */
int l_sidebar_set_on_tab(lua_State *L) {
    int id = static_cast<int>(luaL_checkinteger(L, 1));
    luaL_checktype(L, 2, LUA_TFUNCTION);
    lua_pushvalue(L, 2);
    int ref = luaL_ref(L, LUA_REGISTRYINDEX);
    GetEditor(L)->SetSidebarOnTab(id, ref);
    return 0;
}

/**
 * @brief Implements mep.sidebar_set_active_tab(id, index): switches a sidebar to the 1-based tab (wrapping), firing its on_tab callback.
 * @param L Lua state; arg 1 sidebar id, arg 2 the 1-based tab index.
 * @return Number of values pushed (0).
 */
int l_sidebar_set_active_tab(lua_State *L) {
    int id = static_cast<int>(luaL_checkinteger(L, 1));
    int index = static_cast<int>(luaL_checkinteger(L, 2)) - 1;
    GetEditor(L)->SelectSidebarTab(id, index);
    return 0;
}

/**
 * @brief Implements mep.sidebar_active_tab(id) -> 1-based index of the sidebar's active tab (1 when it has none).
 * @param L Lua state; arg 1 sidebar id.
 * @return Number of values pushed (1).
 */
int l_sidebar_active_tab(lua_State *L) {
    int id = static_cast<int>(luaL_checkinteger(L, 1));
    lua_pushinteger(L, GetEditor(L)->SidebarActiveTab(id) + 1);
    return 1;
}

// mep.sidebar_set_on_preview(id, fn): fn(widget_id) is called whenever the
// row under the cursor changes while sidebar `id` is popped out (mod1+m,
// Editor::ToggleSidebarPopout) -- "" for a section header. The callback
// answers via mep.sidebar_set_preview, either right away or later from a
// job's on_exit (the git status sidebar's `git diff`), so an async source
// needs no special plumbing.
/**
 * @brief Implements mep.sidebar_set_on_preview(id, fn): registers the callback that supplies a sidebar's popout preview.
 * @param L Lua state; arg 1 is the sidebar id, arg 2 the callback, invoked with the cursor widget's id ("" on a section header).
 * @return Number of values pushed (0).
 */
int l_sidebar_set_on_preview(lua_State *L) {
    int id = static_cast<int>(luaL_checkinteger(L, 1));
    luaL_checktype(L, 2, LUA_TFUNCTION);
    lua_pushvalue(L, 2);
    int ref = luaL_ref(L, LUA_REGISTRYINDEX);
    GetEditor(L)->SetSidebarOnPreview(id, ref);
    return 0;
}

// Reads mep.picker_set_preview/mep.sidebar_set_preview's shared spans
// argument -- a Lua array of {row=, col_start=, col_end=, hl=} (all
// 1-indexed, col_end exclusive) -- at stack index `idx`.
/**
 * @brief Reads a Lua array of {row=, col_start=, col_end=, hl=} preview highlight spans into PickerHlSpan structs.
 * @param L Lua state.
 * @param idx Stack index of the array table (anything but a table reads as no spans).
 * @return The parsed spans; entries without an `hl` string are skipped.
 */
std::vector<PickerHlSpan> ReadPreviewSpans(lua_State *L, int idx) {
    std::vector<PickerHlSpan> spans;
    if (!lua_istable(L, idx)) return spans;
    lua_Integer n = static_cast<lua_Integer>(lua_rawlen(L, idx));
    for (lua_Integer i = 1; i <= n; i++) {
        lua_rawgeti(L, idx, i);
        if (lua_istable(L, -1)) {
            lua_getfield(L, -1, "row");
            int row = static_cast<int>(luaL_optinteger(L, -1, 1)) - 1;
            lua_pop(L, 1);
            lua_getfield(L, -1, "col_start");
            int col_start = static_cast<int>(luaL_optinteger(L, -1, 1)) - 1;
            lua_pop(L, 1);
            lua_getfield(L, -1, "col_end");
            int col_end = static_cast<int>(luaL_optinteger(L, -1, col_start + 2)) - 1;
            lua_pop(L, 1);
            lua_getfield(L, -1, "hl");
            if (lua_isstring(L, -1)) {
                PickerHlSpan span;
                span.row = row;
                span.col_start = col_start;
                span.col_end = col_end;
                span.hl_group = lua_tostring(L, -1);
                lua_getfield(L, -2, "bg");
                span.bg = lua_toboolean(L, -1);
                lua_pop(L, 1);
                spans.push_back(std::move(span));
            }
            lua_pop(L, 1);
        }
        lua_pop(L, 1);
    }
    return spans;
}

// mep.sidebar_set_preview(text [, spans [, title [, current_row]]]): the
// popout's preview-column content -- see Editor::SetSidebarPopoutPreview.
// `spans` has mep.picker_set_preview's exact shape; `current_row` is the
// 1-indexed preview line to tint as the row the widget refers to (the
// definition line of a structure item, a todo's headline).
/**
 * @brief Implements mep.sidebar_set_preview(text, spans, title, current_row): sets the popped-out sidebar's preview column.
 * @param L Lua state; arg 1 is the preview text ("" clears it), optional arg 2 an array of {row=, col_start=, col_end=, hl=} spans, optional arg 3 a caption, optional arg 4 the 1-indexed line to tint.
 * @return Number of values pushed (0).
 */
int l_sidebar_set_preview(lua_State *L) {
    size_t len = 0;
    const char *text = luaL_optlstring(L, 1, "", &len);
    std::vector<PickerHlSpan> spans = ReadPreviewSpans(L, 2);
    const char *title = luaL_optstring(L, 3, "");
    int current_row = static_cast<int>(luaL_optinteger(L, 4, 0)) - 1;
    GetEditor(L)->SetSidebarPopoutPreview(std::string(text, len), std::move(spans), title, current_row);
    return 0;
}

// mep.sidebar_set_parent(id, text [, spans [, title [, current_row]]]):
// the popout's optional left column (SidebarInstance::parent_column) --
// `text` nil removes it; the other arguments are mep.sidebar_set_preview's.
/**
 * @brief Implements mep.sidebar_set_parent(id, text, spans, title, current_row): sets or clears a sidebar popout's left parent column.
 * @param L Lua state; arg 1 the sidebar id, arg 2 the text (nil removes the column), optional arg 3 spans, arg 4 a caption, arg 5 the 1-indexed line to tint.
 * @return Number of values pushed (0).
 */
int l_sidebar_set_parent(lua_State *L) {
    const int id = static_cast<int>(luaL_checkinteger(L, 1));
    if (lua_isnoneornil(L, 2)) {
        GetEditor(L)->SetSidebarParentColumn(id, false, "", {}, "", -1);
        return 0;
    }
    size_t len = 0;
    const char *text = luaL_checklstring(L, 2, &len);
    std::vector<PickerHlSpan> spans = ReadPreviewSpans(L, 3);
    const char *title = luaL_optstring(L, 4, "");
    const int current_row = static_cast<int>(luaL_optinteger(L, 5, 0)) - 1;
    GetEditor(L)->SetSidebarParentColumn(id, true, std::string(text, len), std::move(spans), title, current_row);
    return 0;
}

// mep.file_preview_kind(path) -> kind, size: how the file preview float
// would show `path` -- "dir", "image", "pdf", "binary", "text" or
// "missing" -- and its size in bytes (0 for a directory).
/**
 * @brief Implements mep.file_preview_kind(path): classifies a path for the file preview float.
 * @param L Lua state; arg 1 is the path.
 * @return Number of values pushed (2: the kind name and the size in bytes).
 */
int l_file_preview_kind(lua_State *L) {
    const std::string path = luaL_checkstring(L, 1);
    const std::string kind = Editor::FilePreviewKind(path);
    lua_pushlstring(L, kind.data(), kind.size());
    std::error_code ec;
    const std::uintmax_t size = kind == "dir" || kind == "missing" ? 0 : std::filesystem::file_size(path, ec);
    lua_pushinteger(L, ec ? 0 : static_cast<lua_Integer>(size));
    return 2;
}

// mep.file_preview_text(buffer_id, title, text [, spans]): show `text` in
// the file preview float beside the pane showing buffer_id (see
// Editor::FilePreview). `spans` has mep.picker_set_preview's shape.
/**
 * @brief Implements mep.file_preview_text(buffer_id, title, text, spans): shows text in the file preview float.
 * @param L Lua state; arg 1 the anchor buffer id, arg 2 the caption, arg 3 the text, optional arg 4 highlight spans.
 * @return Number of values pushed (0).
 */
int l_file_preview_text(lua_State *L) {
    const int buffer_id = static_cast<int>(luaL_checkinteger(L, 1));
    const char *title = luaL_checkstring(L, 2);
    size_t len = 0;
    const char *text = luaL_checklstring(L, 3, &len);
    std::vector<PickerHlSpan> spans = ReadPreviewSpans(L, 4);
    GetEditor(L)->SetFilePreviewText(buffer_id, title, std::string(text, len), std::move(spans));
    return 0;
}

// mep.file_preview_visual(buffer_id, title, path): show an image or a
// PDF's first page in the file preview float, decoded once the cursor
// has rested on it for a moment.
/**
 * @brief Implements mep.file_preview_visual(buffer_id, title, path): shows a picture or PDF page in the file preview float.
 * @param L Lua state; arg 1 the anchor buffer id, arg 2 the caption, arg 3 the image or PDF path.
 * @return Number of values pushed (0).
 */
int l_file_preview_visual(lua_State *L) {
    const int buffer_id = static_cast<int>(luaL_checkinteger(L, 1));
    const char *title = luaL_checkstring(L, 2);
    const char *path = luaL_checkstring(L, 3);
    GetEditor(L)->SetFilePreviewVisual(buffer_id, title, path);
    return 0;
}

// mep.file_preview_clear(): hide the file preview float.
/**
 * @brief Implements mep.file_preview_clear(): hides the file preview float.
 * @param L Lua state (no arguments).
 * @return Number of values pushed (0).
 */
int l_file_preview_clear(lua_State *L) {
    GetEditor(L)->ClearFilePreview();
    return 0;
}

// mep.sidebar_popout_toggle([id]): pop the focused sidebar (or `id`, if
// it is the focused one) out into the large centered float, or collapse
// it back -- what mod1+m is bound to (kDefaultMod1Bindings, main.cpp).
/**
 * @brief Implements mep.sidebar_popout_toggle([id]): toggles the focused sidebar's popout float.
 * @param L Lua state; optional arg 1 is the sidebar id (default: whichever sidebar has focus).
 * @return Number of values pushed (0).
 */
int l_sidebar_popout_toggle(lua_State *L) {
    int id = static_cast<int>(luaL_optinteger(L, 1, 0));
    Editor *ed = GetEditor(L);
    // With no id it targets the focused sidebar -- and returns false,
    // doing nothing, when no sidebar has focus (the mod1+m binding then
    // maximizes the active pane instead, mep.pane_maximize_toggle).
    if (id == 0 && ed->CurrentMode() != Mode::Sidebar && !ed->SidebarPopoutActive()) {
        lua_pushboolean(L, 0);
        return 1;
    }
    ed->ToggleSidebarPopout(id);
    lua_pushboolean(L, 1);
    return 1;
}

/**
 * @brief Implements mep.pane_maximize_toggle(): maximizes the active pane, or restores the layout from before (Editor::TogglePaneMaximize).
 * @param L Lua state.
 * @return Number of values pushed (1: whether a pane is maximized afterwards).
 */
int l_pane_maximize_toggle(lua_State *L) {
    Editor *ed = GetEditor(L);
    ed->TogglePaneMaximize();
    lua_pushboolean(L, ed->IsPaneMaximized());
    return 1;
}

// mep.notify_sidebar_id()/mep.notify_refresh_pane(): the Notifications
// panel's ensure+render step, split out the same way mep.activity_todo_
// panel/mep_activity_todo_sidebar_id are for the Lua-owned sidebars --
// kBuiltinActivityBar's own mep.notify_open_pane (Lua, <leader>nn) calls
// these then positions/inserts the pane itself via mep.right_sidebar_
// position_pane + mep.sidebar_open_pane(id), since this panel is owned
// entirely in C++ (Editor::RefreshNotifyPane/NotifySidebarId) unlike the
// Lua-owned Todo/Tests sidebars.
/**
 * @brief Implements mep.notify_sidebar_id(): returns the Notifications SidebarInstance id, creating it if needed.
 * @param L Lua state.
 * @return Number of values pushed (1: the sidebar id).
 */
int l_notify_sidebar_id(lua_State *L) {
    lua_pushinteger(L, GetEditor(L)->NotifySidebarId());
    return 1;
}

/**
 * @brief Implements mep.notify_refresh_pane(): ensures the Notifications sidebar exists, refreshes
 * its content, and closes any currently-docked view.
 * @param L Lua state.
 * @return Number of values pushed (0).
 */
int l_notify_refresh_pane(lua_State *L) {
    GetEditor(L)->RefreshNotifyPane();
    return 0;
}

/**
 * @brief Implements mep.sidebar_popout_open(id): opens a sidebar focused and popped out, with no
 * docked column behind the float (closing the popout closes the sidebar).
 * @param L Lua state; arg 1 is the sidebar id.
 * @return Number of values pushed (0).
 */
int l_sidebar_popout_open(lua_State *L) {
    GetEditor(L)->OpenSidebarPopoutOnly(static_cast<int>(luaL_checkinteger(L, 1)));
    return 0;
}

/**
 * @brief Implements mep.sidebar_popout_close(): collapses the popped-out sidebar (if any) back to its docked panel.
 * @param L Lua state.
 * @return Number of values pushed (0).
 */
int l_sidebar_popout_close(lua_State *L) {
    GetEditor(L)->CloseSidebarPopout();
    return 0;
}

/**
 * @brief Implements mep.sidebar_is_popout([id]): reports whether a sidebar (default: any) is currently popped out.
 * @param L Lua state; optional arg 1 is the sidebar id.
 * @return Number of values pushed (1: boolean).
 */
int l_sidebar_is_popout(lua_State *L) {
    Editor *ed = GetEditor(L);
    int id = static_cast<int>(luaL_optinteger(L, 1, 0));
    bool active = ed->SidebarPopoutActive() && (id == 0 || ed->SidebarPopoutId() == id);
    lua_pushboolean(L, active);
    return 1;
}

// mep.read_lines(path [, max_lines]) -> array of lines, or nil if the
// file is neither open in a buffer nor readable. Prefers an open buffer's
// live (possibly unsaved) lines -- see Editor::ReadLinesForPath.
/**
 * @brief Implements mep.read_lines(path, max_lines): returns a file's lines, preferring an open buffer's live contents.
 * @param L Lua state; arg 1 is the path, optional arg 2 caps the line count (a trailing "..." marks truncation).
 * @return Number of values pushed (1: the array of lines, or nil).
 */
int l_read_lines(lua_State *L) {
    const char *path = luaL_checkstring(L, 1);
    int max_lines = static_cast<int>(luaL_optinteger(L, 2, 0));
    std::vector<std::string> lines;
    if (!GetEditor(L)->ReadLinesForPath(path, max_lines, &lines)) {
        lua_pushnil(L);
        return 1;
    }
    lua_createtable(L, static_cast<int>(lines.size()), 0);
    for (size_t i = 0; i < lines.size(); i++) {
        lua_pushlstring(L, lines[i].data(), lines[i].size());
        lua_rawseti(L, -2, static_cast<int>(i) + 1);
    }
    return 1;
}

// mep.buffer_set_on_enter(buffer_id, fn): fn() replaces whatever bare
// Enter/KP_Enter already does in Normal mode (nothing, by default -- see
// SetBufferOnEnter's own comment, editor.h) while `buffer_id` is the
// active pane's buffer. One callback per buffer; re-registering replaces it.
/**
 * @brief Implements mep.buffer_set_on_enter(buffer_id, fn): registers a callback that replaces bare Enter/KP_Enter's default Normal-mode behavior for a buffer.
 * @param L Lua state; arg 1 is the buffer id, arg 2 the callback function.
 * @return Number of values pushed (0).
 */
int l_buffer_set_on_enter(lua_State *L) {
    int buffer_id = static_cast<int>(luaL_checkinteger(L, 1));
    luaL_checktype(L, 2, LUA_TFUNCTION);
    lua_pushvalue(L, 2);
    int ref = luaL_ref(L, LUA_REGISTRYINDEX);
    GetEditor(L)->SetBufferOnEnter(buffer_id, ref);
    return 0;
}

// mep.buffer_set_on_write(buffer_id, fn): fn() replaces `:w`/`:wq`/`ZZ`'s
// real disk write for `buffer_id`. Returning false rejects the write.
// See Editor::SetBufferOnWrite (editor.h).
/**
 * @brief Implements mep.buffer_set_on_write(buffer_id, fn): registers a callback that replaces a buffer's real disk write.
 * @param L Lua state; arg 1 is the buffer id, arg 2 the callback function.
 * @return Number of values pushed (0).
 */
int l_buffer_set_on_write(lua_State *L) {
    int buffer_id = static_cast<int>(luaL_checkinteger(L, 1));
    luaL_checktype(L, 2, LUA_TFUNCTION);
    lua_pushvalue(L, 2);
    int ref = luaL_ref(L, LUA_REGISTRYINDEX);
    GetEditor(L)->SetBufferOnWrite(buffer_id, ref);
    return 0;
}

// mep.buffer_set_on_image_toggle(buffer_id, fn): fn() replaces the builtin
// Shift+I (insert at first non-blank) for `buffer_id` (Editor::
// SetBufferOnImageToggle's own comment, editor.h) while it's the active
// pane's buffer. One callback per buffer; re-registering replaces it.
/**
 * @brief Implements mep.buffer_set_on_image_toggle(buffer_id, fn): registers a callback that
 * replaces bare Shift+I's default Normal-mode behavior for a buffer.
 * @param L Lua state; arg 1 is the buffer id, arg 2 the callback function.
 * @return Number of values pushed (0).
 */
int l_buffer_set_on_image_toggle(lua_State *L) {
    int buffer_id = static_cast<int>(luaL_checkinteger(L, 1));
    luaL_checktype(L, 2, LUA_TFUNCTION);
    lua_pushvalue(L, 2);
    int ref = luaL_ref(L, LUA_REGISTRYINDEX);
    GetEditor(L)->SetBufferOnImageToggle(buffer_id, ref);
    return 0;
}

// mep.buffer_set_on_key(buffer_id, fn): fn(key) is offered every plain
// Normal-mode keypress (a one-character string) while `buffer_id` is the
// active pane's buffer and no operator/count/prefix is pending; returning
// true swallows the key, anything else lets the builtin command run
// (Editor::SetBufferOnKey's own comment, editor.h). Pass nil to clear.
/**
 * @brief Implements mep.buffer_set_on_key(buffer_id, fn): registers a buffer-scoped Normal-mode key filter.
 * @param L Lua state; arg 1 is the buffer id, arg 2 the callback function (or nil to clear).
 * @return Number of values pushed (0).
 */
int l_buffer_set_on_key(lua_State *L) {
    int buffer_id = static_cast<int>(luaL_checkinteger(L, 1));
    int ref = 0;
    if (!lua_isnoneornil(L, 2)) {
        luaL_checktype(L, 2, LUA_TFUNCTION);
        lua_pushvalue(L, 2);
        ref = luaL_ref(L, LUA_REGISTRYINDEX);
    }
    GetEditor(L)->SetBufferOnKey(buffer_id, ref);
    return 0;
}

/**
 * @brief Implements mep.buffer_set_filename(id, name): sets a buffer's raw filename.
 * @param L Lua state; arg 1 is the buffer id, arg 2 the new filename.
 * @return Number of values pushed (0).
 */
int l_buffer_set_filename(lua_State *L) {
    int id = static_cast<int>(luaL_checkinteger(L, 1));
    const char *name = luaL_checkstring(L, 2);
    GetEditor(L)->SetBufferFilenameForLua(id, name);
    return 0;
}

/**
 * @brief Implements mep.buffer_set_hide_line_numbers(id, hide): opts a buffer out of the number/relativenumber gutter.
 * @param L Lua state; arg 1 is the buffer id, arg 2 whether to hide line numbers.
 * @return Number of values pushed (0).
 */
int l_buffer_set_hide_line_numbers(lua_State *L) {
    int id = static_cast<int>(luaL_checkinteger(L, 1));
    bool hide = lua_toboolean(L, 2) != 0;
    GetEditor(L)->SetBufferHideLineNumbers(id, hide);
    return 0;
}

/**
 * @brief Implements mep.buffer_set_footer(id, text, hl?): sets the key hint drawn along the bottom of panes showing a buffer.
 * @param L Lua state; arg 1 is the buffer id, arg 2 the hint text (nil/"" removes it), arg 3 an optional highlight group.
 * @return Number of values pushed (0).
 */
int l_buffer_set_footer(lua_State *L) {
    int id = static_cast<int>(luaL_checkinteger(L, 1));
    const char *text = luaL_optstring(L, 2, "");
    const char *hl = luaL_optstring(L, 3, "");
    GetEditor(L)->SetBufferFooter(id, text, hl);
    return 0;
}

/**
 * @brief Implements mep.buffer_set_wrap(id, wrap): opts a buffer out of :set wrap's soft-wrap.
 * @param L Lua state; arg 1 is the buffer id, arg 2 whether soft-wrap stays enabled for it.
 * @return Number of values pushed (0).
 */
int l_buffer_set_wrap(lua_State *L) {
    int id = static_cast<int>(luaL_checkinteger(L, 1));
    bool wrap = lua_toboolean(L, 2) != 0;
    GetEditor(L)->SetBufferNoWrap(id, !wrap);
    return 0;
}

/**
 * @brief Implements mep.buffer_set_row_cursor(id, on): makes a buffer's cursor select a whole row instead of a character.
 * @param L Lua state; arg 1 is the buffer id, arg 2 whether the row-cursor rendering is on.
 * @return Number of values pushed (0).
 */
int l_buffer_set_row_cursor(lua_State *L) {
    int id = static_cast<int>(luaL_checkinteger(L, 1));
    bool on = lua_toboolean(L, 2) != 0;
    GetEditor(L)->SetBufferRowCursor(id, on);
    return 0;
}

/**
 * @brief Implements mep.buffer_set_unlisted(id, on): hides a buffer from the Buffers sidebar and the buffer picker.
 * @param L Lua state; arg 1 is the buffer id, arg 2 whether the buffer is hidden from those lists.
 * @return Number of values pushed (0).
 */
int l_buffer_set_unlisted(lua_State *L) {
    int id = static_cast<int>(luaL_checkinteger(L, 1));
    bool on = lua_toboolean(L, 2) != 0;
    GetEditor(L)->SetBufferUnlisted(id, on);
    return 0;
}

/**
 * @brief Implements mep.buffer_modified(id): returns whether a buffer has unsaved changes.
 * @param L Lua state; arg 1 is the buffer id.
 * @return Number of values pushed (1: true if modified).
 */
int l_buffer_modified(lua_State *L) {
    int id = static_cast<int>(luaL_checkinteger(L, 1));
    lua_pushboolean(L, GetEditor(L)->BufferModifiedForLua(id));
    return 1;
}

/**
 * @brief Implements mep.sidebar_cursor(): returns the currently-open sidebar's cursor row.
 * @param L Lua state.
 * @return Number of values pushed (1: the 1-indexed cursor row).
 */
int l_sidebar_cursor(lua_State *L) {
    lua_pushinteger(L, GetEditor(L)->SidebarCursor() + 1);
    return 1;
}

/**
 * @brief Implements mep.sidebar_cursor_widget_id(id): looks up the widget id under the cursor in a given sidebar.
 * @param L Lua state; arg 1 is the sidebar id.
 * @return Number of values pushed (1: the widget id string, or nil if none).
 */
int l_sidebar_cursor_widget_id(lua_State *L) {
    int id = static_cast<int>(luaL_checkinteger(L, 1));
    const Editor *ed = GetEditor(L);
    if (lua_toboolean(L, 2) &&
        (ed->CurrentMode() != Mode::SidebarPane || ed->SidebarIdForPaneBuffer(ed->CurrentBufferId()) != id)) return 0;
    std::string wid = ed->SidebarCursorWidgetId(id);
    if (wid.empty()) {
        lua_pushnil(L);
    } else {
        lua_pushstring(L, wid.c_str());
    }
    return 1;
}

// mep.sidebar_is_focused(id) -> bool: whether sidebar `id` currently
// holds keyboard focus (Mode::Sidebar with this id) -- what makes
// mep.sidebar_cursor()'s row belong to it, and what a re-render that
// wants to put the cursor back (mep.sidebar_focus_row) must check first,
// since focusing from any other mode would capture that mode as the one
// to restore to.
/**
 * @brief Implements mep.sidebar_is_focused(id): reports whether a sidebar holds keyboard focus.
 * @param L Lua state; arg 1 is the sidebar id.
 * @return Number of values pushed (1: boolean).
 */
int l_sidebar_is_focused(lua_State *L) {
    int id = static_cast<int>(luaL_checkinteger(L, 1));
    Editor *ed = GetEditor(L);
    lua_pushboolean(L, ed->CurrentMode() == Mode::Sidebar && ed->FocusedSidebarId() == id);
    return 1;
}

// mep.sidebar_focus_row(id, row): focuses sidebar `id` with its cursor on
// 1-indexed flattened `row` (clamped in range) -- Editor::FocusSidebarRow,
// the same call a mouse click on a row makes. A Lua panel uses it to keep
// the cursor on the same row across a re-render that removed rows.
/**
 * @brief Implements mep.sidebar_focus_row(id, row): focuses a sidebar and moves its cursor to a row.
 * @param L Lua state; arg 1 is the sidebar id, arg 2 the 1-indexed row (clamped in range).
 * @return Number of values pushed (0).
 */
int l_sidebar_focus_row(lua_State *L) {
    int id = static_cast<int>(luaL_checkinteger(L, 1));
    int row = static_cast<int>(luaL_checkinteger(L, 2)) - 1;
    GetEditor(L)->FocusSidebarRow(id, std::max(0, row));
    return 0;
}

// Reads a Lua array of {col_start=, col_end=, hl=} spans (1-indexed,
// col_end exclusive -- same convention as mep.ts_captures/mep.deco_add)
// at stack index `idx` into `out`, tagging each with `row` (already
// 0-indexed; the caller picks it -- 0 for a PickerItem's own single-line
// `display`, the preview line index for mep.picker_set_preview). Used by
// both ReadPickerItems' per-item `hl` field and l_picker_set_preview's
// own spans argument -- kBuiltinPickerSources' mep.buffer_search
// (main.cpp) is the first source to populate either.
/**
 * @brief Reads a Lua array of {col_start=, col_end=, hl=} highlight spans into PickerHlSpan structs, tagging each with a caller-supplied row.
 * @param L Lua state.
 * @param idx Stack index of the array table to read.
 * @param row 0-indexed row to stamp onto every span read.
 * @param out Vector to append the parsed spans onto; spans with no `hl` field are skipped.
 */
void ReadPickerHlSpans(lua_State *L, int idx, int row, std::vector<PickerHlSpan> &out) {
    lua_Integer n = static_cast<lua_Integer>(lua_rawlen(L, idx));
    for (lua_Integer i = 1; i <= n; i++) {
        lua_rawgeti(L, idx, i);
        if (lua_istable(L, -1)) {
            PickerHlSpan span;
            span.row = row;
            lua_getfield(L, -1, "col_start");
            span.col_start = static_cast<int>(luaL_optinteger(L, -1, 1)) - 1;
            lua_pop(L, 1);
            lua_getfield(L, -1, "col_end");
            span.col_end = static_cast<int>(luaL_optinteger(L, -1, span.col_start + 2)) - 1;
            lua_pop(L, 1);
            lua_getfield(L, -1, "hl");
            if (lua_isstring(L, -1)) span.hl_group = lua_tostring(L, -1);
            lua_pop(L, 1);
            if (!span.hl_group.empty()) out.push_back(std::move(span));
        }
        lua_pop(L, 1);
    }
}

// Reads a Lua array of items (each either a plain string, or a
// {display=, data=, hl=, key=} table) at stack index `idx` into `out`. `hl`
// (optional) is an array of {col_start=, col_end=, hl=} spans over
// `display` -- see ReadPickerHlSpans above. `key` (optional) is the item's
// primary match text: items whose key matches the query rank above items
// that only match elsewhere in `display` (e.g. in a description column).
/**
 * @brief Reads a Lua array of picker items (each a plain string, or a {display=, data=, hl=} table) into PickerItem structs.
 * @param L Lua state.
 * @param idx Stack index of the array table to read.
 * @param out Vector to append the parsed items onto.
 */
void ReadPickerItems(lua_State *L, int idx, std::vector<PickerItem> &out) {
    lua_Integer n = static_cast<lua_Integer>(lua_rawlen(L, idx));
    for (lua_Integer i = 1; i <= n; i++) {
        lua_rawgeti(L, idx, i);
        PickerItem item;
        if (lua_isstring(L, -1)) {
            item.display = item.data = lua_tostring(L, -1);
        } else if (lua_istable(L, -1)) {
            lua_getfield(L, -1, "display");
            if (lua_isstring(L, -1)) item.display = lua_tostring(L, -1);
            lua_pop(L, 1);
            lua_getfield(L, -1, "data");
            item.data = lua_isstring(L, -1) ? lua_tostring(L, -1) : item.display;
            lua_pop(L, 1);
            lua_getfield(L, -1, "hl");
            if (lua_istable(L, -1)) ReadPickerHlSpans(L, lua_gettop(L), 0, item.spans);
            lua_pop(L, 1);
            lua_getfield(L, -1, "key");
            if (lua_isstring(L, -1)) item.key = lua_tostring(L, -1);
            lua_pop(L, 1);
        }
        out.push_back(std::move(item));
        lua_pop(L, 1);
    }
}

// mep.picker_open(title, items, on_select [, on_query_change [, on_key [,
// on_select_change]]]).
// on_key(key): fires on Ctrl+<letter> for any letter besides N/P (already
// reserved for next/prev) -- e.g. mep.projects()'s Ctrl-A for "add current
// directory". Pass nil for on_query_change (or on_key) to reach a later
// positional arg without one.
// on_select_change(data): fires with the newly-highlighted item's `data`
// every time the highlighted row changes -- arrow/Ctrl-N/Ctrl-P navigation,
// or the query narrowing to a different top match -- *before* Enter/Escape
// commit or cancel. Lets a picker live-preview each candidate as the cursor
// moves over it (e.g. mep.themes() re-tinting the UI live while browsing
// colorschemes), not just once on final selection.
/**
 * @brief Implements mep.picker_open(title, items, on_select, ...): opens the fuzzy picker overlay with the given items and callbacks.
 * @param L Lua state; arg 1 title string, arg 2 items array, arg 3 on_select function, optional arg 4 on_query_change, optional arg 5 on_key, optional arg 6 on_select_change, optional arg 7 raw_results bool.
 * @return Number of values pushed (0).
 */
int l_picker_open(lua_State *L) {
    const char *title = luaL_checkstring(L, 1);
    luaL_checktype(L, 2, LUA_TTABLE);
    luaL_checktype(L, 3, LUA_TFUNCTION);
    std::vector<PickerItem> items;
    ReadPickerItems(L, 2, items);
    lua_pushvalue(L, 3);
    int on_select = luaL_ref(L, LUA_REGISTRYINDEX);
    int on_query_change = LUA_NOREF;
    if (lua_gettop(L) >= 4 && lua_isfunction(L, 4)) {
        lua_pushvalue(L, 4);
        on_query_change = luaL_ref(L, LUA_REGISTRYINDEX);
    }
    int on_key = LUA_NOREF;
    if (lua_gettop(L) >= 5 && lua_isfunction(L, 5)) {
        lua_pushvalue(L, 5);
        on_key = luaL_ref(L, LUA_REGISTRYINDEX);
    }
    int on_select_change = LUA_NOREF;
    if (lua_gettop(L) >= 6 && lua_isfunction(L, 6)) {
        lua_pushvalue(L, 6);
        on_select_change = luaL_ref(L, LUA_REGISTRYINDEX);
    }
    // 7th arg (optional bool): raw_results -- see Editor::OpenPicker's own
    // comment. Only mep.live_grep (kBuiltinPickerSources) passes true.
    bool raw_results = lua_gettop(L) >= 7 && lua_toboolean(L, 7);
    GetEditor(L)->OpenPicker(title, std::move(items), on_select, on_query_change == LUA_NOREF ? 0 : on_query_change,
                              on_key == LUA_NOREF ? 0 : on_key,
                              on_select_change == LUA_NOREF ? 0 : on_select_change, raw_results);
    return 0;
}

/**
 * @brief Implements mep.picker_set_items(items): replaces the open picker's item list in place.
 * @param L Lua state; arg 1 is the array of items.
 * @return Number of values pushed (0).
 */
int l_picker_set_items(lua_State *L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    std::vector<PickerItem> items;
    ReadPickerItems(L, 1, items);
    GetEditor(L)->SetPickerItems(std::move(items));
    return 0;
}

// mep.picker_set_selected(idx): move the open picker's highlighted row to the
// 1-indexed `idx` (clamped to range). Lets a picker that reopens itself after
// mutating its list -- e.g. the new-project wizard toggling a checkbox on
// Enter -- restore the row the user was on instead of snapping back to the top.
/**
 * @brief Implements mep.picker_set_selected(idx): sets the open picker's highlighted row (1-indexed, clamped).
 * @param L Lua state; arg 1 is the 1-indexed row to select.
 * @return Number of values pushed (0).
 */
int l_picker_set_selected(lua_State *L) {
    int idx = static_cast<int>(luaL_checkinteger(L, 1)) - 1;
    GetEditor(L)->SetPickerSelected(idx);
    return 0;
}

// mep.picker_set_query(text): replace the open picker's query (and reset the
// highlight to the top row) without firing on_query_change -- the caller
// refreshes its own items. mep.projects_add_path's Tab completion is the
// first caller.
/**
 * @brief Implements mep.picker_set_query(text): replaces the open picker's query text.
 * @param L Lua state; arg 1 is the new query string.
 * @return Number of values pushed (0).
 */
int l_picker_set_query(lua_State *L) {
    GetEditor(L)->SetPickerQuery(luaL_checkstring(L, 1));
    return 0;
}

// mep.picker_set_preview(text [, spans]): sets the text shown in the
// picker's preview column (NVIM_PARITY_PLAN.md Phase 8 gap, closed) --
// see Editor::SetPickerPreview's own comment. Pass "" to hide the column
// again (e.g. a source whose highlighted item has nothing previewable).
// `spans` (optional) is an array of {row=, col_start=, col_end=, hl=}
// (1-indexed row/col_start, col_end exclusive -- same convention as
// mep.ts_captures) giving per-span syntax highlighting over `text`; a
// span's `row` indexes 1-based into `text` split on '\n'. A span with
// `bg = true` tints the background in its colour instead, leaving the text
// the colour the other spans give it. First consumer
// is kBuiltinPickerSources' mep.buffer_search (main.cpp).
/**
 * @brief Implements mep.picker_set_preview(text, spans): sets (or clears) the picker's preview-column text and optional per-span syntax highlighting.
 * @param L Lua state; arg 1 is preview text, optional arg 2 highlight spans, optional arg 3 a glyph to draw large.
 * @return Number of values pushed (0).
 */
int l_picker_set_preview(lua_State *L) {
    size_t len = 0;
    const char *text = luaL_optlstring(L, 1, "", &len);
    std::vector<PickerHlSpan> spans = ReadPreviewSpans(L, 2);
    GetEditor(L)->SetPickerPreview(std::string(text, len), std::move(spans), luaL_optstring(L, 3, ""));
    return 0;
}

// mep.picker_is_open() -> true while the fuzzy picker overlay is up, so an
// async source (e.g. kBuiltinRunners' target loader) can tell its own
// picker is still showing before calling mep.picker_set_items.
/**
 * @brief Implements mep.picker_is_open(): reports whether the picker overlay is open.
 * @param L Lua state.
 * @return Number of values pushed (1: boolean).
 */
int l_picker_is_open(lua_State *L) {
    lua_pushboolean(L, GetEditor(L)->IsPickerOpen());
    return 1;
}

// mep.picker_set_tabs(names, active): shows a tab strip above the open
// picker's prompt (names = array of labels, active = 1-indexed) -- see
// Editor::SetPickerTabs. The caller swaps items itself (typically from
// on_key's "<Tab>"/"<S-Tab>"); pass {} to hide the strip.
/**
 * @brief Implements mep.picker_set_tabs(names, active): sets the open picker's tab-strip labels and 1-indexed active tab.
 * @param L Lua state; arg 1 array of label strings, arg 2 1-indexed active tab.
 * @return Number of values pushed (0).
 */
int l_picker_set_tabs(lua_State *L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    std::vector<std::string> tabs;
    lua_Integer n = static_cast<lua_Integer>(lua_rawlen(L, 1));
    for (lua_Integer i = 1; i <= n; i++) {
        lua_rawgeti(L, 1, i);
        if (lua_isstring(L, -1)) tabs.emplace_back(lua_tostring(L, -1));
        lua_pop(L, 1);
    }
    int active = static_cast<int>(luaL_optinteger(L, 2, 1)) - 1;
    GetEditor(L)->SetPickerTabs(std::move(tabs), active);
    return 0;
}

/**
 * @brief Implements mep.picker_close(): closes the open picker without invoking its on_select callback.
 * @param L Lua state.
 * @return Number of values pushed (0).
 */
int l_picker_close(lua_State *L) {
    GetEditor(L)->ClosePickerDiscardingCallbacks();
    return 0;
}

// mep.picker_set_hint(text): the open picker's own keys (its on_key
// Ctrl-letters, e.g. "C-a: add current dir"), drawn in the footer ahead
// of the standard Enter/Esc/C-n/C-p hint. Call right after picker_open --
// every open starts with no hint.
/**
 * @brief Implements mep.picker_set_hint(text): sets the open picker's footer key hint.
 * @param L Lua state; arg 1 is the hint text.
 * @return Number of values pushed (0).
 */
int l_picker_set_hint(lua_State *L) {
    // Optional 2nd arg (bool): when true, show only this hint -- suppress the
    // standard "Enter: select   Esc: close ..." suffix (for pickers that rebind
    // Enter, e.g. the new-project wizard's Enter-toggles-checkbox).
    bool replace_standard = lua_gettop(L) >= 2 && lua_toboolean(L, 2);
    GetEditor(L)->SetPickerHint(luaL_checkstring(L, 1), replace_standard);
    return 0;
}

// mep.roam_graph_open(title, nodes, edges, on_select): opens the Roam
// backlink-graph view (NVIM_PARITY_PLAN.md Phase 37's flagged "no fuzzy
// backlink-graph visualization" gap, closed -- see Editor::OpenRoamGraph's
// own comment, and main.cpp's DrawRoamGraphOverlay, for the deterministic
// ring-layout scope decision this makes instead of a full force-directed
// simulation). `nodes` is an array of {id=, title=, path=, hop=} tables
// (exactly one node should have hop=0: the note the view is centered on);
// `edges` is an array of {a=, b=} 1-based indices into `nodes`, one per
// link between two nodes in the set. `on_select(path)` is called with the
// chosen node's `path` on Enter, or with no argument if the view is
// dismissed via Escape -- the same nil-on-cancel convention as
// mep.picker_open's on_select.
/**
 * @brief Implements mep.roam_graph_open(title, nodes, edges, on_select): opens the Roam backlink-graph overlay.
 * @param L Lua state; arg 1 title string, arg 2 array of {id=, title=, path=, hop=} node tables, arg 3 array of {a=, b=} 1-based edge index pairs, arg 4 on_select function called with the chosen node's path (or no argument on cancel).
 * @return Number of values pushed (0).
 */
int l_roam_graph_open(lua_State *L) {
    const char *title = luaL_checkstring(L, 1);
    luaL_checktype(L, 2, LUA_TTABLE);
    luaL_checktype(L, 3, LUA_TTABLE);
    luaL_checktype(L, 4, LUA_TFUNCTION);

    std::vector<RoamGraphNode> nodes;
    lua_Integer n_nodes = static_cast<lua_Integer>(lua_rawlen(L, 2));
    for (lua_Integer i = 1; i <= n_nodes; i++) {
        lua_rawgeti(L, 2, i);
        RoamGraphNode node;
        if (lua_istable(L, -1)) {
            lua_getfield(L, -1, "id");
            if (lua_isstring(L, -1)) node.id = lua_tostring(L, -1);
            lua_pop(L, 1);
            lua_getfield(L, -1, "title");
            if (lua_isstring(L, -1)) node.title = lua_tostring(L, -1);
            lua_pop(L, 1);
            lua_getfield(L, -1, "path");
            if (lua_isstring(L, -1)) node.path = lua_tostring(L, -1);
            lua_pop(L, 1);
            lua_getfield(L, -1, "hop");
            if (lua_isnumber(L, -1)) node.hop = static_cast<int>(lua_tointeger(L, -1));
            lua_pop(L, 1);
        }
        nodes.push_back(std::move(node));
        lua_pop(L, 1);
    }

    std::vector<RoamGraphEdge> edges;
    lua_Integer n_edges = static_cast<lua_Integer>(lua_rawlen(L, 3));
    for (lua_Integer i = 1; i <= n_edges; i++) {
        lua_rawgeti(L, 3, i);
        RoamGraphEdge edge;
        if (lua_istable(L, -1)) {
            lua_getfield(L, -1, "a");
            int a = lua_isnumber(L, -1) ? static_cast<int>(lua_tointeger(L, -1)) : 0;
            lua_pop(L, 1);
            lua_getfield(L, -1, "b");
            int b = lua_isnumber(L, -1) ? static_cast<int>(lua_tointeger(L, -1)) : 0;
            lua_pop(L, 1);
            edge.a = a - 1;  // Lua is 1-based; RoamGraphEdge indices are 0-based.
            edge.b = b - 1;
        }
        edges.push_back(edge);
        lua_pop(L, 1);
    }

    lua_pushvalue(L, 4);
    int on_select = luaL_ref(L, LUA_REGISTRYINDEX);
    GetEditor(L)->OpenRoamGraph(title, std::move(nodes), std::move(edges), on_select);
    return 0;
}

/**
 * @brief Implements mep.roam_graph_close(): closes the Roam graph overlay without invoking its on_select callback.
 * @param L Lua state.
 * @return Number of values pushed (0).
 */
int l_roam_graph_close(lua_State *L) {
    GetEditor(L)->CloseRoamGraphDiscardingCallback();
    return 0;
}

// mep.buffer_list() -> array of {display=label, data=buffer_id (as string)}.
/**
 * @brief Implements mep.buffer_list(): lists every open buffer as {display=, data=} picker items.
 * @param L Lua state.
 * @return Number of values pushed (1: the array of buffer entries).
 */
int l_buffer_list(lua_State *L) {
    const Editor *ed = GetEditor(L);
    // Workspace-scoped by default (WORKSPACES_PLAN.md Phase 4);
    // mep.buffer_list(true) lists every workspace's buffers.
    const bool all = lua_toboolean(L, 1) != 0;
    int n = ed->BufferCountForLua();
    lua_newtable(L);
    int out_i = 1;
    for (int id = 0; id < n; id++) {
        if (!all && !ed->BufferInActiveWorkspace(id)) continue;
        std::string label = ed->BufferLabelForLua(id);
        if (label.empty()) continue;
        lua_newtable(L);
        lua_pushstring(L, label.c_str());
        lua_setfield(L, -2, "display");
        lua_pushstring(L, std::to_string(id).c_str());
        lua_setfield(L, -2, "data");
        lua_rawseti(L, -2, out_i++);
    }
    return 1;
}

/**
 * @brief Implements mep.buffer_switch(id): switches the focused pane to show a given buffer.
 * @param L Lua state; arg 1 is the buffer id.
 * @return Number of values pushed (0).
 */
int l_buffer_switch(lua_State *L) {
    int id = static_cast<int>(luaL_checkinteger(L, 1));
    GetEditor(L)->SwitchToBufferForLua(id);
    return 0;
}

// mep.buffer_open_beside(id, direction?) -> pane id: shows buffer `id`
// in the focused pane when that's an ordinary document pane -- plain
// mep.buffer_switch -- but in the nearest non-navigator pane in
// `direction` ('right' by default, else 'left'/'up'/'down') when the
// focused pane is itself a list you pick things from: the Buffers
// sidebar opened as a pane, the file tree, git status. Splits that way
// when there's no such neighbor. This is what keeps the Buffers
// sidebar's own rows from opening *over* the sidebar you clicked in.
/**
 * @brief Implements mep.buffer_open_beside(id, direction?): shows a buffer in a pane that isn't a navigator, splitting if need be.
 * @param L Lua state; arg 1 is the buffer id, optional arg 2 the direction to look in (default "right").
 * @return Number of values pushed (1: the pane id it landed in, or -1).
 */
int l_buffer_open_beside(lua_State *L) {
    int id = static_cast<int>(luaL_checkinteger(L, 1));
    const char *dir = luaL_optstring(L, 2, "right");
    lua_pushinteger(L, GetEditor(L)->OpenBufferBeside(id, dir));
    return 1;
}

// mep.buffer_filename(id) -> raw path, '' for a terminal/unsaved buffer.
/**
 * @brief Implements mep.buffer_filename(id): returns a buffer's file path.
 * @param L Lua state; arg 1 is the buffer id.
 * @return Number of values pushed (1: the path, or "" for a terminal/unsaved buffer).
 */
int l_buffer_filename(lua_State *L) {
    int id = static_cast<int>(luaL_checkinteger(L, 1));
    lua_pushstring(L, GetEditor(L)->BufferFilenameForLua(id).c_str());
    return 1;
}

// mep.buffer_count() -> number of open buffers (cheap poll target, unlike
// mep.buffer_list() which allocates a full label table every call).
/**
 * @brief Implements mep.buffer_count(): returns the number of currently open buffers.
 * @param L Lua state.
 * @return Number of values pushed (1: the buffer count).
 */
int l_buffer_count(lua_State *L) {
    lua_pushinteger(L, GetEditor(L)->BufferCountForLua());
    return 1;
}

// mep.pane_buffers() -> array of buffer ids currently shown by a pane in
// the active tab's own split layout (Editor::PaneBuffersInActiveTab) --
// for a script that wants to "find an already-open terminal pane"
// without spawning one itself (kBuiltinTermSend).
/**
 * @brief Implements mep.pane_buffers(): lists the buffer ids shown by panes in the active tab's split layout.
 * @param L Lua state.
 * @return Number of values pushed (1: the array of buffer ids).
 */
int l_pane_buffers(lua_State *L) {
    std::vector<int> ids = GetEditor(L)->PaneBuffersInActiveTab();
    lua_createtable(L, static_cast<int>(ids.size()), 0);
    for (size_t i = 0; i < ids.size(); i++) {
        lua_pushinteger(L, ids[i]);
        lua_rawseti(L, -2, static_cast<int>(i) + 1);
    }
    return 1;
}

// mep.pane_focus_buffer(id) -> bool (true if some pane in the active tab
// already shows buffer id, now focused; false, no-op, otherwise).
/**
 * @brief Implements mep.pane_focus_buffer(id): focuses whichever pane in the active tab already shows a given buffer.
 * @param L Lua state; arg 1 is the buffer id.
 * @return Number of values pushed (1: true if a pane was found and focused, false otherwise).
 */
int l_pane_focus_buffer(lua_State *L) {
    int id = static_cast<int>(luaL_checkinteger(L, 1));
    lua_pushboolean(L, GetEditor(L)->FocusPaneShowingBuffer(id));
    return 1;
}

// mep.jump_to_buffer(id) -> bool: mep.pane_focus_buffer's cross-workspace,
// cross-tab big sibling (Editor::JumpToBuffer) -- switches to the buffer's
// workspace, then the tab and pane holding it (activating a hidden buffer
// tab if that's where it is), showing it in the current pane as a last
// resort. False only for an invalid id / an unswitchable workspace.
/**
 * @brief Implements mep.jump_to_buffer(id): switches workspace/tab/pane to land on a buffer wherever it lives.
 * @param L Lua state; arg 1 is the buffer id.
 * @return Number of values pushed (1: boolean success).
 */
int l_jump_to_buffer(lua_State *L) {
    int id = static_cast<int>(luaL_checkinteger(L, 1));
    lua_pushboolean(L, GetEditor(L)->JumpToBuffer(id));
    return 1;
}

// mep.reveal_buffer(id[, to_top]) -> bool: mep.jump_to_buffer's
// "show it, don't go there" sibling (Editor::RevealBuffer) -- brings the
// buffer to the front of whichever pane in the active tab holds it, hidden
// buffer tabs included, and leaves focus/cursor/mode exactly where they
// were. False when no pane in the active tab holds it (no current-pane
// fallback, unlike jump_to_buffer). to_top also parks that pane's own
// cursor on line 1, for a buffer whose text was just wholly replaced.
/**
 * @brief Implements mep.reveal_buffer(id[, to_top]): brings a buffer to the front of its own pane without moving focus.
 * @param L Lua state; arg 1 is the buffer id, optional arg 2 resets that pane's cursor to the first line.
 * @return Number of values pushed (1: true if a pane in the active tab holds that buffer).
 */
int l_reveal_buffer(lua_State *L) {
    int id = static_cast<int>(luaL_checkinteger(L, 1));
    bool to_top = lua_toboolean(L, 2) != 0;
    lua_pushboolean(L, GetEditor(L)->RevealBuffer(id, to_top));
    return 1;
}

// mep.buffer_text_cols(id) -> how many text columns the pane (in the active
// tab) showing `id` draws, or nil if no pane shows it / it was never drawn
// -- see Pane::text_cols. Lets a Lua-rendered buffer (kBuiltinLanguageUiR's
// Help tab) hard-wrap prose to the pane's real width.
/**
 * @brief Implements mep.buffer_text_cols(id): returns the text column budget of the pane showing a buffer.
 * @param L Lua state; arg 1 is the buffer id.
 * @return Number of values pushed (1: the column count, or nil if no pane in the active tab shows that buffer).
 */
int l_buffer_text_cols(lua_State *L) {
    int id = static_cast<int>(luaL_checkinteger(L, 1));
    int cols = GetEditor(L)->TextColsForBuffer(id);
    if (cols <= 0) {
        lua_pushnil(L);
    } else {
        lua_pushinteger(L, cols);
    }
    return 1;
}

// mep.buffer_workspace(id) -> workspace id owning the buffer, or nil for an
// unscoped buffer (-1: dashboard/scratch) or an invalid id. Pair with
// mep.workspace_list() for the name.
/**
 * @brief Implements mep.buffer_workspace(id): the stable id of the workspace a buffer belongs to.
 * @param L Lua state; arg 1 is the buffer id.
 * @return Number of values pushed (1: integer workspace id, or nil).
 */
/**
 * @brief Implements mep.buffer_valid(id): whether a buffer id still names an open (not deleted) buffer.
 * @param L Lua state; arg 1 is the buffer id.
 * @return Number of values pushed (1: boolean).
 */
int l_buffer_valid(lua_State *L) {
    lua_pushboolean(L, GetEditor(L)->BufferIsLive(static_cast<int>(luaL_checkinteger(L, 1))));
    return 1;
}

int l_buffer_workspace(lua_State *L) {
    int id = static_cast<int>(luaL_checkinteger(L, 1));
    int ws = GetEditor(L)->BufferWorkspaceId(id);
    if (ws < 0) {
        lua_pushnil(L);
    } else {
        lua_pushinteger(L, ws);
    }
    return 1;
}

// mep.terminal_info(buffer_id) -> {title=, exited=, exit_code= [, run_state=, run_seconds=]} for a real
// `:terminal` buffer, nil otherwise. `title` is the live one: whatever the
// program last set via an OSC 0/1/2 title sequence (Claude Code keeps its
// current task summary there, which is what the AI-agents sidebar shows as
// the running task), falling back to the argv[0]/`:terminal <cmd>` label.
/**
 * @brief Implements mep.terminal_info(buffer_id): live title and exit state of a `:terminal` buffer.
 * @param L Lua state; arg 1 is the buffer id.
 * @return Number of values pushed (1: table, or nil for a non-terminal buffer).
 */
int l_terminal_info(lua_State *L) {
    int id = static_cast<int>(luaL_checkinteger(L, 1));
    const TerminalSession *sess = GetEditor(L)->GetTerminal(id);
    if (!sess) {
        lua_pushnil(L);
        return 1;
    }
    const std::string &title = (sess->vterm && !sess->vterm->Title().empty()) ? sess->vterm->Title() : sess->title;
    lua_createtable(L, 0, 3);
    lua_pushlstring(L, title.data(), title.size());
    lua_setfield(L, -2, "title");
    lua_pushboolean(L, sess->exited);
    lua_setfield(L, -2, "exited");
    lua_pushinteger(L, sess->exit_code);
    lua_setfield(L, -2, "exit_code");
    // The run timer (mep.terminal_run_timer), when there is one to show:
    // run_state is 'running' or 'done', run_seconds the elapsed time or the
    // total (absent for a run that finished too quickly to be timed).
    const TermRunTimer &timer = sess->run_timer;
    if (timer.state != TermRunTimer::State::Idle) {
        const bool done = timer.state == TermRunTimer::State::Done;
        lua_pushstring(L, done ? "done" : "running");
        lua_setfield(L, -2, "run_state");
        if (!done || timer.duration >= 0) {
            lua_pushnumber(L, done ? timer.duration : GetEditor(L)->TerminalRunTimerElapsed(id));
            lua_setfield(L, -2, "run_seconds");
        }
    }
    return 1;
}

// mep.buffer_cursor_row(id) -> row (1-indexed, matching mep.cursor()) of
// whichever pane in the active tab shows buffer id, or nil if no pane
// shows it -- unlike mep.cursor(), doesn't require that pane to be
// focused (kBuiltinStructure's split-pane outline uses this to track its
// source buffer's cursor while the outline pane itself has focus).
/**
 * @brief Implements mep.buffer_cursor_row(id): returns the cursor row of whichever pane in the active tab shows a given buffer.
 * @param L Lua state; arg 1 is the buffer id.
 * @return Number of values pushed (1: the 1-indexed row, or nil if no pane in the active tab shows that buffer).
 */
int l_buffer_cursor_row(lua_State *L) {
    int id = static_cast<int>(luaL_checkinteger(L, 1));
    int row = GetEditor(L)->CursorRowForBuffer(id);
    if (row < 0) {
        lua_pushnil(L);
    } else {
        lua_pushinteger(L, row + 1);
    }
    return 1;
}

// mep.command_names() -> array of registered mep.command() names.
/**
 * @brief Implements mep.command_names(): lists the names of every command registered with mep.command().
 * @param L Lua state.
 * @return Number of values pushed (1: the array of command names).
 */
int l_command_names(lua_State *L) {
    std::vector<std::string> names = GetEditor(L)->LuaCommandNames();
    lua_newtable(L);
    for (size_t i = 0; i < names.size(); i++) {
        lua_pushstring(L, names[i].c_str());
        lua_rawseti(L, -2, static_cast<int>(i) + 1);
    }
    return 1;
}

// mep.colorscheme(name) -> bool (false if `name` isn't a registered palette).
/**
 * @brief Implements mep.colorscheme(name): applies a named color theme.
 * @param L Lua state; arg 1 is the theme name.
 * @return Number of values pushed (1: true on success, false if the name isn't a registered palette).
 */
int l_colorscheme(lua_State *L) {
    const char *name = luaL_checkstring(L, 1);
    lua_pushboolean(L, GetEditor(L)->ApplyTheme(name));
    return 1;
}

/**
 * @brief Implements mep.theme_names(): lists the names of every registered color theme.
 * @param L Lua state.
 * @return Number of values pushed (1: the array of theme names).
 */
int l_theme_names(lua_State *L) {
    std::vector<std::string> names = GetEditor(L)->ThemeNames();
    lua_newtable(L);
    for (size_t i = 0; i < names.size(); i++) {
        lua_pushstring(L, names[i].c_str());
        lua_rawseti(L, -2, static_cast<int>(i) + 1);
    }
    return 1;
}

/**
 * @brief Implements mep.current_theme(): returns the name of the currently active color theme.
 * @param L Lua state.
 * @return Number of values pushed (1: the current theme name).
 */
int l_current_theme(lua_State *L) {
    lua_pushstring(L, GetEditor(L)->CurrentThemeName().c_str());
    return 1;
}

// Per-pane buffer tabs + auto-layouts (Phase 14).
// mep.pane_open(path_or_buffer_id): a string opens (or reuses) that
// file's buffer; an integer adds that already-open buffer -- a terminal
// or unsaved one included, which have no path to reopen by (the Buffers
// picker's C-i).
/**
 * @brief Implements mep.pane_open(path_or_buffer_id): opens a file, or an existing buffer by id, as a buffer tab in the focused pane.
 * @param L Lua state; arg 1 is the file path, or an integer buffer id.
 * @return Number of values pushed (0).
 */
int l_pane_open(lua_State *L) {
    if (lua_isinteger(L, 1)) {
        GetEditor(L)->PaneOpenBufferIdInTab(static_cast<int>(lua_tointeger(L, 1)));
        return 0;
    }
    const char *path = luaL_checkstring(L, 1);
    GetEditor(L)->PaneOpenBufferInTab(path);
    return 0;
}
/**
 * @brief Implements mep.pane_next_buffer(): switches the focused pane to its next buffer tab.
 * @param L Lua state.
 * @return Number of values pushed (0).
 */
int l_pane_next_buffer(lua_State *L) {
    GetEditor(L)->PaneNextBufferTab();
    return 0;
}
/**
 * @brief Implements mep.pane_prev_buffer(): switches the focused pane to its previous buffer tab.
 * @param L Lua state.
 * @return Number of values pushed (0).
 */
int l_pane_prev_buffer(lua_State *L) {
    GetEditor(L)->PanePrevBufferTab();
    return 0;
}
/**
 * @brief Implements mep.pane_close_buffer(): closes the focused pane's current buffer tab.
 * @param L Lua state.
 * @return Number of values pushed (0).
 */
int l_pane_close_buffer(lua_State *L) {
    GetEditor(L)->PaneCloseBufferTab();
    return 0;
}
/**
 * @brief Implements mep.pane_move_buffer(dir): moves the focused pane's current buffer tab to a neighboring pane.
 * @param L Lua state; arg 1 is the direction string.
 * @return Number of values pushed (0).
 */
int l_pane_move_buffer(lua_State *L) {
    const char *dir = luaL_checkstring(L, 1);
    GetEditor(L)->PaneMoveBufferTabToNeighbor(dir);
    return 0;
}
/**
 * @brief Implements mep.pane_reorder_buffer(delta): moves the focused pane's active buffer tab `delta` places along that pane's own tab strip (wrapping), leaving it the active tab.
 * @param L Lua state; arg 1 is the signed number of places (1 = one to the right).
 * @return Number of values pushed (0).
 */
int l_pane_reorder_buffer(lua_State *L) {
    GetEditor(L)->MovePaneBufferTab(static_cast<int>(luaL_checkinteger(L, 1)));
    return 0;
}
/**
 * @brief Implements mep.swap_pane(dir): swaps the focused pane with its neighbor in that direction, focus travelling with the pane that moved.
 * @param L Lua state; arg 1 is the direction string ("left"/"down"/"up"/"right").
 * @return Number of values pushed (0).
 */
int l_swap_pane(lua_State *L) {
    const char *dir = luaL_checkstring(L, 1);
    GetEditor(L)->SwapPaneDirection(dir);
    return 0;
}
/**
 * @brief Implements mep.layout(kind): applies a named pane auto-layout.
 * @param L Lua state; arg 1 is the layout kind name.
 * @return Number of values pushed (0).
 */
int l_layout(lua_State *L) {
    const char *kind = luaL_checkstring(L, 1);
    GetEditor(L)->ApplyLayout(kind);
    return 0;
}

// mep.list_dir(path) -> array of {name=, is_dir=, mtime=}, directories first
// then files, both alphabetical (Phase 15 file tree). Editor::ListDirectory
// handles native vs. wasm (routed through the `just run-wasm` loopback bridge,
// same as :e/:w/:source -- empty when there's no bridge, e.g. a bare
// browser tab) so this is just the Lua table conversion. `mtime` (native
// builds only, always 0 under wasm) is an opaque comparable number, not a
// real timestamp -- see DirEntry::mtime's own comment (editor.h).
/**
 * @brief Implements mep.list_dir(path): lists a directory's entries, directories first then alphabetically.
 * @param L Lua state; arg 1 is the directory path.
 * @return Number of values pushed (1: the array of {name=, is_dir=, mtime=} entries).
 */
int l_list_dir(lua_State *L) {
    const char *path = luaL_checkstring(L, 1);
    std::vector<Editor::DirEntry> entries = GetEditor(L)->ListDirectory(path);
    // Sort directories before files, then alphabetically by name.
    std::sort(entries.begin(), entries.end(), [](const Editor::DirEntry &a, const Editor::DirEntry &b) {
        if (a.is_dir != b.is_dir) return a.is_dir;  // directories first
        return a.name < b.name;
    });
    lua_newtable(L);
    for (size_t i = 0; i < entries.size(); i++) {
        lua_newtable(L);
        lua_pushstring(L, entries[i].name.c_str());
        lua_setfield(L, -2, "name");
        lua_pushboolean(L, entries[i].is_dir);
        lua_setfield(L, -2, "is_dir");
        lua_pushnumber(L, entries[i].mtime);
        lua_setfield(L, -2, "mtime");
        lua_rawseti(L, -2, static_cast<int>(i) + 1);
    }
    return 1;
}

// mep.is_image_path(path): thin wrapper around the native IsImagePath
// (image_doc.h/cpp, the extension check Editor::LoadFile's own IsImagePath
// branch uses) so Lua callers can filter a mep.list_dir listing down to
// images without re-duplicating the extension list -- kBuiltinFileTree's
// image-viewer toggle is the first caller.
/**
 * @brief Implements mep.is_image_path(path): checks whether a path's extension is a
 * recognized image format.
 * @param L Lua state; arg 1 is the path (only its extension is examined).
 * @return Number of values pushed (1: true/false).
 */
int l_is_image_path(lua_State *L) {
    const char *path = luaL_checkstring(L, 1);
    lua_pushboolean(L, IsViewerImagePath(path));
    return 1;
}

// Filesystem write primitives for the file tree's create/rename/delete
// keybindings (Phase 15) -- native-only, same as list_dir/persist.h.
/**
 * @brief Implements mep.fs_mkdir(path): creates a directory (native builds only).
 * @param L Lua state; arg 1 is the directory path.
 * @return Number of values pushed (1: true on success, false on error or under wasm).
 */
int l_fs_mkdir(lua_State *L) {
    const char *path = luaL_checkstring(L, 1);
#if !defined(__EMSCRIPTEN__)
    std::error_code ec;
    std::filesystem::create_directory(path, ec);
    lua_pushboolean(L, !ec);
#else
    lua_pushboolean(L, false);
#endif
    return 1;
}

/**
 * @brief Implements mep.fs_mkdirp(path): creates a directory and every missing parent (native builds only).
 * @param L Lua state; arg 1 is the directory path.
 * @return Number of values pushed (1: true when the directory exists afterwards, false on error or under wasm).
 */
int l_fs_mkdirp(lua_State *L) {
    const char *path = luaL_checkstring(L, 1);
#if !defined(__EMSCRIPTEN__)
    std::error_code ec;
    std::filesystem::create_directories(path, ec);
    // create_directories reports "created nothing" for a directory that
    // was already there, which is a success for a `:mkdirp yes` caller.
    lua_pushboolean(L, !ec || std::filesystem::is_directory(path, ec));
#else
    lua_pushboolean(L, false);
#endif
    return 1;
}

/**
 * @brief Implements mep.fs_exists(path): reports whether a file or directory exists at `path`.
 * @param L Lua state; arg 1 is the path to test.
 * @return Number of values pushed (1: true if something exists at that path, false otherwise or under wasm).
 */
int l_fs_exists(lua_State *L) {
    const char *path = luaL_checkstring(L, 1);
#if !defined(__EMSCRIPTEN__)
    std::error_code ec;
    lua_pushboolean(L, std::filesystem::exists(path, ec) && !ec);
#else
    lua_pushboolean(L, false);
#endif
    return 1;
}

/**
 * @brief Implements mep.fs_mtime(path): the last modification time of a file or directory.
 * @param L Lua state; arg 1 is the path.
 * @return Number of values pushed (1: the time as an integer in file-clock ticks -- only for
 * comparing with another fs_mtime of the same path -- or nil when nothing is there or under wasm).
 */
int l_fs_mtime(lua_State *L) {
    const char *path = luaL_checkstring(L, 1);
#if !defined(__EMSCRIPTEN__)
    std::error_code ec;
    const auto t = std::filesystem::last_write_time(path, ec);
    if (!ec) {
        // (libc++'s file clock counts in a 128-bit integer)
        lua_pushinteger(L, static_cast<lua_Integer>(static_cast<long long>(t.time_since_epoch().count())));
        return 1;
    }
#endif
    lua_pushnil(L);
    return 1;
}

/**
 * @brief Implements mep.fs_chmod(path, mode): sets a file's permission bits (native builds only).
 * @param L Lua state; arg 1 is the file path, arg 2 the mode as an integer (already octal-decoded).
 * @return Number of values pushed (1: true on success, false on error or under wasm).
 */
int l_fs_chmod(lua_State *L) {
    const char *path = luaL_checkstring(L, 1);
    const lua_Integer mode = luaL_checkinteger(L, 2);
#if !defined(__EMSCRIPTEN__)
    std::error_code ec;
    std::filesystem::permissions(path, static_cast<std::filesystem::perms>(mode & 07777),
                                 std::filesystem::perm_options::replace, ec);
    lua_pushboolean(L, !ec);
#else
    lua_pushboolean(L, false);
#endif
    return 1;
}

/**
 * @brief Implements mep.fs_create_file(path): creates an empty file if it doesn't already exist (native builds only).
 * @param L Lua state; arg 1 is the file path.
 * @return Number of values pushed (1: true on success, false on error or under wasm).
 */
int l_fs_create_file(lua_State *L) {
    const char *path = luaL_checkstring(L, 1);
    bool ok = false;
#if !defined(__EMSCRIPTEN__)
    // NOLINTBEGIN(cppcoreguidelines-owning-memory) -- fopen/fclose matched
    // within this same scope (existence-probe pattern, not a real leak);
    // this codebase has no GSL dependency for gsl::owner<> annotations.
    FILE *f = std::fopen(path, "ab");
    if (f) {
        ok = true;
        std::fclose(f);
    }
    // NOLINTEND(cppcoreguidelines-owning-memory)
#endif
    lua_pushboolean(L, ok);
    return 1;
}

/**
 * @brief Implements mep.fs_rename(from, to): renames/moves a file or directory (native builds only), retargeting any open buffers under `from`.
 * @param L Lua state; arg 1 is the source path, arg 2 the destination path.
 * @return Number of values pushed (1: true on success, false on error or under wasm).
 */
int l_fs_rename(lua_State *L) {
    const char *from = luaL_checkstring(L, 1);
    const char *to = luaL_checkstring(L, 2);
#if !defined(__EMSCRIPTEN__)
    std::error_code ec;
    std::filesystem::rename(from, to, ec);
    if (!ec) GetEditor(L)->RetargetBuffersForRenamedPath(from, to);
    lua_pushboolean(L, !ec);
#else
    lua_pushboolean(L, false);
#endif
    return 1;
}

/**
 * @brief Implements mep.fs_delete(path): recursively deletes a file or directory (native builds only), closing any open buffers under it.
 * @param L Lua state; arg 1 is the path to delete.
 * @return Number of values pushed (1: true on success, false on error or under wasm).
 */
int l_fs_delete(lua_State *L) {
    const char *path = luaL_checkstring(L, 1);
#if !defined(__EMSCRIPTEN__)
    std::error_code ec;
    std::filesystem::remove_all(path, ec);
    if (!ec) GetEditor(L)->CloseBuffersForRemovedPath(path);
    lua_pushboolean(L, !ec);
#else
    lua_pushboolean(L, false);
#endif
    return 1;
}

/**
 * @brief Implements mep.fs_copy(from, to): recursively copies a file or directory (native builds only).
 * @param L Lua state; arg 1 is the source path, arg 2 the destination path.
 * @return Number of values pushed (1: true on success, false on error or under wasm).
 */
int l_fs_copy(lua_State *L) {
    const char *from = luaL_checkstring(L, 1);
    const char *to = luaL_checkstring(L, 2);
#if !defined(__EMSCRIPTEN__)
    std::error_code ec;
    std::filesystem::copy(from, to, std::filesystem::copy_options::recursive | std::filesystem::copy_options::copy_symlinks,
                           ec);
    lua_pushboolean(L, !ec);
#else
    lua_pushboolean(L, false);
#endif
    return 1;
}

// mep.fs_image_stamps(dir[, max_depth]): the picture files under `dir`, each with what
// changes when it is written, so a caller can snapshot them before running
// a program and see afterwards which pictures it drew -- whatever language
// it is in and wherever under `dir` it chose to save them (a mepml block's
// file= capture). Hidden and build-tool directories are skipped and the
// walk is bounded (max_depth 6 by default; 0 is `dir` alone, no
// subdirectories), so a document in a large tree costs little.
/**
 * @brief Implements mep.fs_image_stamps(dir): lists the image files under a directory with their write stamps.
 * @param L Lua state; arg 1 is the directory to walk, optional arg 2 how many directory levels to descend.
 * @return Number of values pushed (1: a table mapping each image's path relative to `dir` to
 * {stamp = "<mtime>:<size>", mtime = <integer, file-clock ticks>}; empty under wasm or on error).
 */
int l_fs_image_stamps(lua_State *L) {
    const char *dir = luaL_checkstring(L, 1);
    const int max_depth = static_cast<int>(luaL_optinteger(L, 2, 6));
    lua_newtable(L);
#if !defined(__EMSCRIPTEN__)
    namespace fs = std::filesystem;
    // (Pictures, and the videos a block's file= may ask for.)
    static const char *const kExts[] = {".png", ".svg", ".jpg", ".jpeg", ".gif", ".bmp", ".webp", ".pdf",
                                        ".mp4", ".m4v", ".mov", ".webm", ".mkv", ".avi", ".ogv"};
    static const char *const kSkip[] = {"node_modules", "_deps", "target", "__pycache__", "CMakeFiles"};
    constexpr int kMaxEntries = 20000;
    std::error_code ec;
    fs::recursive_directory_iterator it(dir, fs::directory_options::skip_permission_denied, ec), end;
    int seen = 0;
    for (; !ec && it != end && seen < kMaxEntries; it.increment(ec), ++seen) {
        const fs::directory_entry &e = *it;
        const std::string name = e.path().filename().string();
        std::error_code sec;
        if (e.is_directory(sec)) {
            bool skip = name.empty() || name[0] == '.' || it.depth() >= max_depth;
            for (const char *s : kSkip) skip = skip || name == s;
            if (skip) it.disable_recursion_pending();
            continue;
        }
        if (!e.is_regular_file(sec)) continue;
        std::string ext = e.path().extension().string();
        std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return std::tolower(c); });
        if (std::find_if(std::begin(kExts), std::end(kExts), [&](const char *x) { return ext == x; }) == std::end(kExts))
            continue;
        // (libc++'s file clock counts in a 128-bit integer)
        const long long mtime = static_cast<long long>(e.last_write_time(sec).time_since_epoch().count());
        const unsigned long long size = static_cast<unsigned long long>(e.file_size(sec));
        if (sec) continue;
        lua_newtable(L);
        lua_pushstring(L, (std::to_string(mtime) + ":" + std::to_string(size)).c_str());
        lua_setfield(L, -2, "stamp");
        lua_pushinteger(L, static_cast<lua_Integer>(mtime));
        lua_setfield(L, -2, "mtime");
        lua_setfield(L, -2, e.path().lexically_relative(dir).generic_string().c_str());
    }
#endif
    return 1;
}

// Persisted project-root list (Phase 16), stored at
// $XDG_DATA_HOME/mep/projects.json as {"projects": [path, ...]} natively,
// or via the `just run-wasm` loopback bridge under wasm (no real filesystem/env
// vars in that sandbox to compute the path from) -- see
// Editor::ListProjects/AddProject/RemoveProject for the platform split.
/**
 * @brief Implements mep.project_list(): lists the persisted project-root paths.
 * @param L Lua state.
 * @return Number of values pushed (1: the array of project paths).
 */
int l_project_list(lua_State *L) {
    std::vector<std::string> list = GetEditor(L)->ListProjects();
    lua_newtable(L);
    for (size_t i = 0; i < list.size(); i++) {
        lua_pushstring(L, list[i].c_str());
        lua_rawseti(L, -2, static_cast<int>(i) + 1);
    }
    return 1;
}

/**
 * @brief Implements mep.project_add(path): adds a path to the persisted project-root list.
 * @param L Lua state; arg 1 is the path to add.
 * @return Number of values pushed (1: whether the project list was saved).
 */
int l_project_add(lua_State *L) {
    const char *path = luaL_checkstring(L, 1);
    const bool ok = GetEditor(L)->AddProject(path);
    if (!ok) GetEditor(L)->Notify("Could not save project list; check the data directory is writable", Editor::NotifyLevel::Error);
    lua_pushboolean(L, ok);
    return 1;
}

/**
 * @brief Implements mep.project_remove(path): removes a path from the persisted project-root list.
 * @param L Lua state; arg 1 is the path to remove.
 * @return Number of values pushed (0).
 */
int l_project_remove(lua_State *L) {
    const char *path = luaL_checkstring(L, 1);
    GetEditor(L)->RemoveProject(path);
    return 0;
}

// --- Workspaces / projects (WORKSPACES_PLAN.md Phase 2) --------------------

/**
 * @brief Pushes one workspace as a Lua table {id, name, root, branch, primary, creating, git_dirty, layout_restored, active, index}.
 * @param L Lua state.
 * @param ws The workspace to describe.
 * @param active Whether it is the active workspace of its project.
 * @param index Its 1-based position within its project.
 */
void PushWorkspaceTable(lua_State *L, const Workspace &ws, bool active, int index) {
    lua_newtable(L);
    lua_pushinteger(L, ws.id);
    lua_setfield(L, -2, "id");
    lua_pushstring(L, ws.name.c_str());
    lua_setfield(L, -2, "name");
    lua_pushstring(L, ws.root.c_str());
    lua_setfield(L, -2, "root");
    lua_pushstring(L, ws.branch.c_str());
    lua_setfield(L, -2, "branch");
    lua_pushboolean(L, ws.primary);
    lua_setfield(L, -2, "primary");
    lua_pushboolean(L, ws.creating);
    lua_setfield(L, -2, "creating");
    lua_pushboolean(L, ws.git_dirty);
    lua_setfield(L, -2, "git_dirty");
    lua_pushboolean(L, ws.layout_restored);
    lua_setfield(L, -2, "layout_restored");
    lua_pushboolean(L, active);
    lua_setfield(L, -2, "active");
    lua_pushinteger(L, index);
    lua_setfield(L, -2, "index");
}

/**
 * @brief Resolves a Lua workspace argument: an integer is a stable workspace id, a string is a name or 1-based index.
 * @param L Lua state.
 * @param idx Stack index of the argument (nil/absent = the active workspace).
 * @return The workspace id, or -1 if nothing matches.
 */
int WorkspaceIdFromLuaArg(lua_State *L, int idx) {
    const Editor *ed = GetEditor(L);
    if (lua_isnoneornil(L, idx)) return ed->ActiveWorkspace().id;
    if (lua_isinteger(L, idx)) {
        int id = static_cast<int>(lua_tointeger(L, idx));
        return ed->FindWorkspace(id) ? id : -1;
    }
    const char *name = lua_tostring(L, idx);
    return name ? ed->ResolveWorkspaceArg(name) : -1;
}

/**
 * @brief Implements mep.workspace_list(): every workspace of the active project, in bar order.
 * @param L Lua state.
 * @return Number of values pushed (1: array of workspace tables).
 */
int l_workspace_list(lua_State *L) {
    const Editor *ed = GetEditor(L);
    const Project &project = ed->ActiveProject();
    lua_newtable(L);
    for (size_t i = 0; i < project.workspaces.size(); i++) {
        PushWorkspaceTable(L, project.workspaces[i], static_cast<int>(i) == project.active_workspace,
                           static_cast<int>(i) + 1);
        lua_rawseti(L, -2, static_cast<lua_Integer>(i) + 1);
    }
    return 1;
}

/**
 * @brief Implements mep.workspace_current(): the active workspace's table.
 * @param L Lua state.
 * @return Number of values pushed (1).
 */
int l_workspace_current(lua_State *L) {
    const Editor *ed = GetEditor(L);
    PushWorkspaceTable(L, ed->ActiveWorkspace(), true, ed->ActiveWorkspaceIndex() + 1);
    return 1;
}

/**
 * @brief Implements mep.workspace_root(): the active workspace's root directory (== mep.getcwd() by decision 4).
 * @param L Lua state.
 * @return Number of values pushed (1: the path).
 */
int l_workspace_root(lua_State *L) {
    lua_pushstring(L, GetEditor(L)->ActiveRoot().c_str());
    return 1;
}

#if !defined(__EMSCRIPTEN__) && (defined(__linux__) || defined(__APPLE__) || defined(_WIN32))
// The running executable's own path -- /proc/self/exe on Linux,
// _NSGetExecutablePath on macOS, GetModuleFileNameW on Windows -- or empty
// if the platform couldn't say.
// Resolved from the process itself rather than the CWD for the reasons
// documented at both call sites below (the CWD follows the active
// workspace).
std::string SelfExecutablePath() {
#if defined(_WIN32)
    std::wstring wide(32768, L'\0');
    const DWORD wlen = GetModuleFileNameW(nullptr, wide.data(), static_cast<DWORD>(wide.size()));
    if (wlen > 0 && wlen < wide.size()) {
        wide.resize(wlen);
        return std::filesystem::path(wide).string();
    }
#elif defined(__linux__)
    std::array<char, 4096> exe_path{};
    ssize_t len = readlink("/proc/self/exe", exe_path.data(), exe_path.size() - 1);
    if (len > 0) return std::string(exe_path.data(), static_cast<size_t>(len));
#else
    std::array<char, 4096> exe_path{};
    uint32_t exe_size = static_cast<uint32_t>(exe_path.size());
    if (_NSGetExecutablePath(exe_path.data(), &exe_size) == 0) return std::string(exe_path.data());
#endif
    return std::string();
}
#endif

// mep.bundled_help_root(): the installed rendered help directory. Project-local
// help/ remains supported by kBuiltinHelp, but normal projects should not
// make the built-in Help command appear to do nothing just because they do
// not carry a copy of the documentation.
int l_bundled_help_root(lua_State *L) {
#if !defined(__EMSCRIPTEN__)
    std::error_code ec;
    auto is_help_root = [&ec](const std::filesystem::path &path) {
        return std::filesystem::is_regular_file(path / "intro.html", ec);
    };

#if defined(__linux__) || defined(__APPLE__) || defined(_WIN32)
    // A packaged native binary lives in <prefix>/bin; its data is installed
    // in <prefix>/share/mep/help. Resolve the executable's own path rather
    // than relying on the process CWD, which follows the active workspace.
    std::string exe = SelfExecutablePath();
    if (!exe.empty()) {
        std::filesystem::path installed =
            std::filesystem::path(exe).parent_path().parent_path() / "share/mep/help";
        if (is_help_root(installed)) {
            lua_pushstring(L, installed.string().c_str());
            return 1;
        }
    }
#endif

#if defined(MEP_SOURCE_HELP_DIR)
    std::filesystem::path source = MEP_SOURCE_HELP_DIR;
    if (is_help_root(source)) {
        lua_pushstring(L, source.string().c_str());
        return 1;
    }
#endif
#endif
    lua_pushliteral(L, "");
    return 1;
}

// mep.bundled_tool(name): the absolute path of a helper binary that ships
// beside `mep` itself (today: `mep-org-lsp`, spawned by kBuiltinLsp's
// `org_ls` registry entry), or the bare name when there is none there.
//
// Resolved through /proc/self/exe rather than the process CWD for the
// same reason mep.bundled_help_root is: the CWD follows the active
// workspace, so a relative guess would break the moment a user switches
// workspace. The bare-name fallback is not a failure path -- it lets a
// system-installed or hand-built server on PATH win when mep itself was
// run out of a directory that has no copy of it, which is exactly what
// every other entry in mep.lsp_servers already relies on.
/**
 * @brief Implements mep.bundled_tool(name): resolves a helper binary installed beside the running `mep`.
 * @param L Lua state; arg 1 is the helper's file name, e.g. "mep-org-lsp".
 * @return Number of values pushed (1: the absolute path if that file exists beside `mep`, else `name` unchanged).
 */
int l_bundled_tool(lua_State *L) {
    const char *name = luaL_checkstring(L, 1);
#if !defined(__EMSCRIPTEN__) && (defined(__linux__) || defined(__APPLE__) || defined(_WIN32))
    std::string exe = SelfExecutablePath();
    if (!exe.empty()) {
        std::error_code ec;
        std::filesystem::path sibling = std::filesystem::path(exe).parent_path() / name;
#if defined(_WIN32)
        if (!sibling.has_extension()) sibling += ".exe";
#endif
        if (std::filesystem::is_regular_file(sibling, ec) && !ec) {
            lua_pushstring(L, sibling.string().c_str());
            return 1;
        }
    }
#endif
    lua_pushstring(L, name);
    return 1;
}

/**
 * @brief Implements mep.workspace_new(name [, attach_existing]): `:wsnew[!] name`.
 * @param L Lua state; arg 1 is the name, optional arg 2 attaches to an existing branch.
 * @return Number of values pushed (0).
 */
int l_workspace_new(lua_State *L) {
    const char *name = luaL_checkstring(L, 1);
    GetEditor(L)->WorkspaceCreate(name, lua_toboolean(L, 2) != 0);
    return 0;
}

/**
 * @brief Implements mep.workspace_switch(id|name): activates a workspace.
 * @param L Lua state.
 * @return Number of values pushed (1: true on success).
 */
int l_workspace_switch(lua_State *L) {
    int id = WorkspaceIdFromLuaArg(L, 1);
    lua_pushboolean(L, id >= 0 && GetEditor(L)->WorkspaceSwitch(id));
    return 1;
}

/**
 * @brief Implements mep.workspace_delete(id|name [, force]): `:wsdelete[!]`.
 * @param L Lua state.
 * @return Number of values pushed (1: true on success).
 */
int l_workspace_delete(lua_State *L) {
    Editor *ed = GetEditor(L);
    std::string arg;
    if (lua_isinteger(L, 1)) {
        const Workspace *ws = ed->FindWorkspace(static_cast<int>(lua_tointeger(L, 1)));
        if (!ws) {
            lua_pushboolean(L, false);
            return 1;
        }
        arg = ws->name;
    } else if (const char *name = lua_tostring(L, 1)) {
        arg = name;
    }
    const int before = ed->WorkspaceCount();
    ed->WorkspaceRemove(arg, lua_toboolean(L, 2) != 0);
    lua_pushboolean(L, ed->WorkspaceCount() < before);
    return 1;
}

/**
 * @brief Implements mep.workspace_reset([force]) -> ok, err: empties the active workspace back to one fresh pane.
 * @param L Lua state.
 * @return Number of values pushed (1 on success: true; 2 on failure: false plus the status-line reason).
 */
int l_workspace_reset(lua_State *L) {
    Editor *ed = GetEditor(L);
    if (ed->WorkspaceReset(ed->ActiveWorkspace().id, lua_toboolean(L, 1) != 0)) {
        lua_pushboolean(L, true);
        return 1;
    }
    lua_pushboolean(L, false);
    lua_pushstring(L, ed->StatusMessage().c_str());
    return 2;
}

/**
 * @brief Implements mep.workspace_rename(id|name, new_name).
 * @param L Lua state.
 * @return Number of values pushed (1: true on success).
 */
int l_workspace_rename(lua_State *L) {
    int id = WorkspaceIdFromLuaArg(L, 1);
    const char *name = luaL_checkstring(L, 2);
    lua_pushboolean(L, id >= 0 && GetEditor(L)->WorkspaceRename(id, name));
    return 1;
}

/**
 * @brief Implements mep.workspace_next() / mep.workspace_previous().
 */
int l_workspace_next(lua_State *L) {
    GetEditor(L)->WorkspaceNext();
    return 0;
}
int l_workspace_previous(lua_State *L) {
    GetEditor(L)->WorkspacePrevious();
    return 0;
}

/** @brief Pushes one project as {id, name, root, is_git, git_toplevel, workspace_count, active, index}. */
void PushProjectTable(lua_State *L, const Project &p, bool active, int index) {
    lua_newtable(L);
    lua_pushinteger(L, p.id);
    lua_setfield(L, -2, "id");
    lua_pushstring(L, p.name.c_str());
    lua_setfield(L, -2, "name");
    lua_pushstring(L, p.root.c_str());
    lua_setfield(L, -2, "root");
    lua_pushboolean(L, p.is_git);
    lua_setfield(L, -2, "is_git");
    lua_pushstring(L, p.git_toplevel.c_str());
    lua_setfield(L, -2, "git_toplevel");
    lua_pushinteger(L, static_cast<lua_Integer>(p.workspaces.size()));
    lua_setfield(L, -2, "workspace_count");
    lua_pushboolean(L, active);
    lua_setfield(L, -2, "active");
    lua_pushinteger(L, index);
    lua_setfield(L, -2, "index");
}

/** @brief Integer = project id, string = name / 1-based index / root; nil = active project. */
int ProjectIdFromLuaArg(lua_State *L, int idx) {
    const Editor *ed = GetEditor(L);
    if (lua_isnoneornil(L, idx)) return ed->ActiveProject().id;
    if (lua_isinteger(L, idx)) {
        int id = static_cast<int>(lua_tointeger(L, idx));
        return ed->FindProject(id) ? id : -1;
    }
    const char *name = lua_tostring(L, idx);
    return name ? ed->ResolveProjectArg(name) : -1;
}

/** @brief Implements mep.project_load(dir) -> id, restored: loads (or switches to) a project (WORKSPACES_PLAN.md Phase 9). */
int l_project_load(lua_State *L) {
    bool restored = false;
    int id = GetEditor(L)->ProjectLoad(luaL_checkstring(L, 1), &restored);
    if (id < 0) {
        lua_pushnil(L);
        lua_pushboolean(L, false);
        return 2;
    }
    lua_pushinteger(L, id);
    lua_pushboolean(L, restored);
    return 2;
}
/** @brief Implements mep.project_current(). */
int l_project_current(lua_State *L) {
    const Editor *ed = GetEditor(L);
    PushProjectTable(L, ed->ActiveProject(), true, ed->ActiveProjectIndex() + 1);
    return 1;
}
/** @brief Implements mep.project_loaded_list(): every loaded project, in load order. */
int l_project_loaded_list(lua_State *L) {
    const Editor *ed = GetEditor(L);
    lua_newtable(L);
    for (int i = 0; i < ed->ProjectCount(); i++) {
        PushProjectTable(L, ed->ProjectAt(i), i == ed->ActiveProjectIndex(), i + 1);
        lua_rawseti(L, -2, i + 1);
    }
    return 1;
}
/** @brief Implements mep.project_switch(id|name). */
int l_project_switch(lua_State *L) {
    int id = ProjectIdFromLuaArg(L, 1);
    lua_pushboolean(L, id >= 0 && GetEditor(L)->ProjectSwitch(id));
    return 1;
}
/** @brief Implements mep.project_close(id|name [, force]). */
int l_project_close(lua_State *L) {
    int id = ProjectIdFromLuaArg(L, 1);
    lua_pushboolean(L, id >= 0 && GetEditor(L)->ProjectClose(id, lua_toboolean(L, 2) != 0));
    return 1;
}
int l_project_next(lua_State *L) {
    GetEditor(L)->ProjectNext();
    return 0;
}
int l_project_previous(lua_State *L) {
    GetEditor(L)->ProjectPrevious();
    return 0;
}
/** @brief Implements mep.workspace_state_save() / mep.workspace_state_restore(): `:wssave` / `:wsrestore`. */
int l_workspace_state_save(lua_State *L) {
    Editor *ed = GetEditor(L);
    lua_pushboolean(L, ed->SaveWorkspaceState(ed->ActiveProject().id));
    return 1;
}
int l_workspace_state_restore(lua_State *L) {
    Editor *ed = GetEditor(L);
    lua_pushboolean(L, ed->RestoreWorkspaceState(ed->ActiveProject().id, false));
    return 1;
}

/** @brief Implements mep.workspace_adopt(path_or_branch): `:wsadopt`. */
int l_workspace_adopt(lua_State *L) {
    GetEditor(L)->WorkspaceAdopt(luaL_checkstring(L, 1));
    return 0;
}
/** @brief Implements mep.workspace_prune(): `:wsprune`. */
int l_workspace_prune(lua_State *L) {
    GetEditor(L)->WorkspacePrune();
    return 0;
}
/** @brief Implements mep.workspace_set_git_dirty(id, bool): Phase 7's optional `+` marker. */
int l_workspace_set_git_dirty(lua_State *L) {
    Workspace *ws = GetEditor(L)->FindWorkspace(static_cast<int>(luaL_checkinteger(L, 1)));
    if (ws) ws->git_dirty = lua_toboolean(L, 2) != 0;
    return 0;
}
/** @brief Implements mep.workspace_set_restore(bool): backs mep.opt.restore_workspaces. */
int l_workspace_set_restore(lua_State *L) {
    GetEditor(L)->SetRestoreWorkspaces(lua_toboolean(L, 1) != 0);
    return 0;
}
/** @brief Implements mep.workspace_set_restore_layouts(bool): backs mep.opt.restore_layouts. */
int l_workspace_set_restore_layouts(lua_State *L) {
    GetEditor(L)->SetRestoreLayouts(lua_toboolean(L, 1) != 0);
    return 0;
}
/** @brief Implements mep.model3d_set_blend_importer(name): backs mep.opt.blend_importer ('builtin', 'auto' or 'blender'). */
int l_model3d_set_blend_importer(lua_State *L) {
    // builtin: mep's own .blend reader (the default); auto: the reader, then
    // the Blender CLI when it fails; blender: always the CLI. Returns the
    // importer now in effect; an unknown name raises an error.
    BlendImporter mode = BlendImporter::Builtin;
    const char *name = lua_tostring(L, 1);
    if (!ParseBlendImporter(name ? name : "", &mode)) {
        return luaL_error(L, "blend_importer: expected 'builtin', 'auto' or 'blender', got '%s'", name ? name : "?");
    }
    SetBlendImporter(mode);
    lua_pushstring(L, BlendImporterName(mode));
    return 1;
}
/** @brief Implements mep.workspace_set_worktree_dir(dir): backs mep.opt.worktree_dir. */
int l_workspace_set_worktree_dir(lua_State *L) {
    const char *dir = lua_tostring(L, 1);
    GetEditor(L)->SetWorktreeDirOverride(dir ? dir : "");
    return 0;
}

/**
 * @brief Implements mep.workspace_change_epoch(): counter bumped on every workspace/project change, for mep.on_workspace_changed.
 * @param L Lua state.
 * @return Number of values pushed (1).
 */
int l_workspace_change_epoch(lua_State *L) {
    lua_pushinteger(L, GetEditor(L)->WorkspaceChangeEpoch());
    return 1;
}

/**
 * @brief Implements mep.getcwd(): returns the process's current working directory (native builds only).
 * @param L Lua state.
 * @return Number of values pushed (1: the cwd path, or "" on error or under wasm).
 */
int l_getcwd(lua_State *L) {
#if !defined(__EMSCRIPTEN__)
    std::error_code ec;
    std::string cwd = std::filesystem::current_path(ec).string();
    lua_pushstring(L, ec ? "" : cwd.c_str());
#else
    lua_pushstring(L, "");
#endif
    return 1;
}

/**
 * @brief Implements mep.chdir(path): changes the process's current working directory (native builds only).
 * @param L Lua state; arg 1 is the target directory.
 * @return Number of values pushed (1: true on success, false on error or under wasm).
 */
int l_chdir(lua_State *L) {
    const char *path = luaL_checkstring(L, 1);
#if !defined(__EMSCRIPTEN__)
    std::error_code ec;
    std::filesystem::current_path(path, ec);
    lua_pushboolean(L, !ec);
#else
    lua_pushboolean(L, false);
#endif
    return 1;
}

// Generic JSON<->Lua marshaling (NVIM_PARITY_PLAN.md Part V Phase 20): LSP
// (and later DAP) messages are arbitrarily-shaped JSON, so a one-off
// per-field reader (the pattern every earlier Lua binding in this file
// uses) doesn't scale -- this is the first consumer that genuinely needs
// generic conversion in both directions.
//
// A JSON array marshals to a Lua array-table (1-indexed, `n` field for
// disambiguating a trailing-nil/empty array from an object); a JSON object
// marshals to a plain Lua table keyed by string; JSON null marshals to a
// unique lightuserdata sentinel (not Lua nil) so an object field
// explicitly set to null survives the round trip distinguishably from an
// absent field -- callers that don't care can treat it as falsy.
void *kJsonNullSentinel = reinterpret_cast<void *>(0x1);
// The empty JSON *array*. LuaToJson below reads "array" off a table's
// contiguous 1..n integer key run, so an empty Lua table is
// indistinguishable from an empty object and marshals as `{}` -- leaving
// `[]` simply unexpressible from Lua. That is not a hypothetical: the
// Copilot language server rejects `workspace/executeCommand` outright
// ("Schema validation failed ... Expected tuple") when its `arguments`
// field is `{}` *or* absent, and only accepts `[]`, so a command taking
// no arguments could not be invoked at all without this.
void *kJsonEmptyArraySentinel = reinterpret_cast<void *>(0x2);

/**
 * @brief Recursively pushes a Json value onto the Lua stack, encoding JSON null as a unique lightuserdata sentinel rather than Lua nil so an object field explicitly set to null survives the round trip distinguishably from an absent field.
 * @param L Lua state.
 * @param v Json value to push.
 */
void PushJson(lua_State *L, const Json &v) {
    switch (v.type()) {
        case Json::Type::Null:
            lua_pushlightuserdata(L, kJsonNullSentinel);
            break;
        case Json::Type::Bool:
            lua_pushboolean(L, v.as_bool());
            break;
        case Json::Type::Number:
            lua_pushnumber(L, v.as_double());
            break;
        case Json::Type::String:
            lua_pushlstring(L, v.as_string().data(), v.as_string().size());
            break;
        case Json::Type::Array: {
            lua_newtable(L);
            const auto &items = v.items();
            for (size_t i = 0; i < items.size(); i++) {
                PushJson(L, items[i]);
                lua_rawseti(L, -2, static_cast<int>(i) + 1);
            }
            break;
        }
        case Json::Type::Object: {
            lua_newtable(L);
            for (const auto &kv : v.fields()) {
                PushJson(L, kv.second);
                lua_setfield(L, -2, kv.first.c_str());
            }
            break;
        }
    }
}

/**
 * @brief Recursively converts a Lua value at a stack index into a Json value; a table with a contiguous 1..n integer key run becomes a Json array, otherwise a Json object keyed by its string fields.
 * @param L Lua state.
 * @param idx Stack index of the value to convert.
 * @return The converted Json value.
 */
Json LuaToJson(lua_State *L, int idx) {
    idx = lua_absindex(L, idx);
    int t = lua_type(L, idx);
    if (t == LUA_TNIL) return Json();
    if (t == LUA_TLIGHTUSERDATA && lua_touserdata(L, idx) == kJsonNullSentinel) return Json();
    if (t == LUA_TLIGHTUSERDATA && lua_touserdata(L, idx) == kJsonEmptyArraySentinel) return Json::Array();
    if (t == LUA_TBOOLEAN) return Json(static_cast<bool>(lua_toboolean(L, idx)));
    if (t == LUA_TNUMBER) return Json(lua_tonumber(L, idx));
    if (t == LUA_TSTRING) {
        size_t len = 0;
        const char *s = lua_tolstring(L, idx, &len);
        return Json(std::string(s, len));
    }
    if (t == LUA_TTABLE) {
        // Array if it has a contiguous 1..n integer key run (lua_rawlen);
        // Lua tables built by literal `{...}` syntax or by this file's own
        // sequential push loops always satisfy that. Otherwise, object.
        lua_Integer n = static_cast<lua_Integer>(lua_rawlen(L, idx));
        if (n > 0) {
            Json arr = Json::Array();
            for (lua_Integer i = 1; i <= n; i++) {
                lua_rawgeti(L, idx, i);
                arr.push_back(LuaToJson(L, -1));
                lua_pop(L, 1);
            }
            return arr;
        }
        Json obj = Json::Object();
        lua_pushnil(L);
        while (lua_next(L, idx) != 0) {
            if (lua_type(L, -2) == LUA_TSTRING) {
                obj[lua_tostring(L, -2)] = LuaToJson(L, -1);
            }
            lua_pop(L, 1);
        }
        return obj;
    }
    return Json();
}

// Same as PushJson, except JSON null pushes as a real Lua nil rather
// than the kJsonNullSentinel, *including nested nulls* (this recurses
// into itself, not PushJson, for array/object children -- a thin
// wrapper delegating non-null values to PushJson would still sentinel-
// encode nulls nested inside them). kBuiltinAi's own mep_ai_json_decode
// (LUA_TO_CPP_PLAN.md Phase AI) always returned plain nil for null
// (its own hand-rolled decoder predates/is independent of the LSP
// null-sentinel convention, and downstream AI/Leetcode code relies on
// a null field reading falsy, e.g. `tool_calls[idx].id` from a
// streamed delta that hasn't set an id yet) -- ported to reuse this
// file's own Json engine (now with real surrogate-pair \u handling,
// json.h) without changing that observable behavior.
/**
 * @brief Same as PushJson, but pushes JSON null (including nested nulls) as a real Lua nil instead of the sentinel, and integer-subtypes any numerically whole JSON number so tostring() shows "1" rather than "1.0".
 * @param L Lua state.
 * @param v Json value to push.
 */
void PushJsonNilNull(lua_State *L, const Json &v) {
    switch (v.type()) {
        case Json::Type::Null:
            lua_pushnil(L);
            break;
        case Json::Type::Bool:
            lua_pushboolean(L, v.as_bool());
            break;
        case Json::Type::Number: {
            // The original hand-rolled decoder's own `tonumber(...)` gives a
            // real Lua *integer* subtype for source text with no '.'/'e'
            // (so `tostring()` shows "1", not "1.0") -- Json::Number only
            // ever stores a double, losing that source-text distinction, so
            // this approximates it by integer-subtyping any numerically
            // whole value instead (the overwhelmingly common real case --
            // token counts, tool-call/content-block indices -- and only
            // differs from the original for a JSON number deliberately
            // written with a redundant ".0" that's still numerically whole,
            // which round-tripped as a Lua float either way there too).
            double d = v.as_double();
            long long as_ll = static_cast<long long>(d);
            if (static_cast<double>(as_ll) == d) {
                lua_pushinteger(L, as_ll);
            } else {
                lua_pushnumber(L, d);
            }
            break;
        }
        case Json::Type::String:
            lua_pushlstring(L, v.as_string().data(), v.as_string().size());
            break;
        case Json::Type::Array: {
            lua_newtable(L);
            const auto &items = v.items();
            for (size_t i = 0; i < items.size(); i++) {
                PushJsonNilNull(L, items[i]);
                lua_rawseti(L, -2, static_cast<int>(i) + 1);
            }
            break;
        }
        case Json::Type::Object: {
            lua_newtable(L);
            for (const auto &kv : v.fields()) {
                PushJsonNilNull(L, kv.second);
                lua_setfield(L, -2, kv.first.c_str());
            }
            break;
        }
    }
}

// LSP documentSymbol kind numbers -> the same short names
// kBuiltinSymbols' own MEP_SYMBOL_KIND table used to map (main.cpp) --
// https://microsoft.github.io/language-server-protocol/specifications/lsp/3.17/specification/#symbolKind,
// trimmed to the subset that table covered rather than all 26.
/**
 * @brief Maps an LSP SymbolKind number to its short display name, matching the subset kBuiltinSymbols' own lookup table covered.
 * @param kind LSP SymbolKind integer.
 * @return The short kind name, or "?" if unrecognized.
 */
const char *LspSymbolKindName(int kind) {
    switch (kind) {
        case 2: return "module";
        case 5: return "class";
        case 6: return "method";
        case 7: return "property";
        case 9: return "enum";
        case 10: return "enummember";
        case 12: return "function";
        case 13: return "variable";
        case 14: return "constant";
        default: return "?";
    }
}

struct LspSymbolRow {
    int row = 0;
    std::string text;
};

// Recursively flattens an LSP textDocument/documentSymbol response (an
// array of DocumentSymbol objects, each possibly nested via `children`)
// into a depth-first list of display rows -- the tree-walk half of
// kBuiltinSymbols' mep.lsp_symbols_refresh (main.cpp), which used to be a
// local recursive `add(sym, depth)` Lua closure. `row` is 0-indexed here;
// the caller (mep.set_cursor via a Lua on_click closure, since sidebar
// widgets are still Lua-ref-driven) adds 1 back.
/**
 * @brief Recursively flattens an LSP documentSymbol response (each entry possibly nested via `children`) into a depth-first list of display rows.
 * @param syms Array of LSP DocumentSymbol JSON objects.
 * @param depth Current nesting depth, used to indent each row's text.
 * @param out Vector appended with one {row, text} entry per symbol, depth-first.
 */
void FlattenLspSymbols(const Json &syms, int depth, std::vector<LspSymbolRow> *out) {
    for (const Json &sym : syms.items()) {
        const Json &range = sym.contains("range") && !sym.get("range").is_null() ? sym.get("range")
                                                                                   : sym.get("location").get("range");
        int row = range.is_object() ? range.get("start").get("line").as_int(0) : 0;
        std::string text(static_cast<size_t>(depth) * 2, ' ');
        text += sym.get("name").as_string();
        text += "  [";
        text += LspSymbolKindName(sym.get("kind").as_int(0));
        text += "]";
        out->push_back({row, std::move(text)});
        const Json &children = sym.get("children");
        if (children.is_array()) FlattenLspSymbols(children, depth + 1, out);
    }
}

// mep.lsp_symbols_flatten(result) -> array of {row, text} (1-indexed row),
// depth-first over `result` (a textDocument/documentSymbol response, once
// mep_lsp_result has already unwrapped it from the raw JSON-RPC message).
namespace {
// mep_doc_split_param's own port: "name: type" (python/typescript/rust/
// kotlin convention) first, else "type name" (c/go/java convention, name
// = trailing identifier) -- see kBuiltinDocs' own comment (main.cpp) for
// why this is a best-effort heuristic, not a real per-grammar parser.
struct DocSigParam {
    std::string name;
    std::string type;
    bool has_type = false;
};

/**
 * @brief Splits a signature-help parameter label into a name and (if present) a type, trying "name: type" first and falling back to "type name".
 * @param label Raw parameter label text.
 * @return The parsed name/type/has_type triple.
 */
DocSigParam SplitDocParam(const std::string &label) {
    // "name: type"
    size_t k = 0;
    while (k < label.size() && (std::isalnum(static_cast<unsigned char>(label[k])) || label[k] == '_')) k++;
    if (k > 0) {
        size_t p = k;
        while (p < label.size() && std::isspace(static_cast<unsigned char>(label[p]))) p++;
        if (p < label.size() && label[p] == ':') {
            p++;
            while (p < label.size() && std::isspace(static_cast<unsigned char>(label[p]))) p++;
            if (p < label.size()) return {label.substr(0, k), label.substr(p), true};
        }
    }
    // "type name" -- name is the maximal trailing [%w_] run, preceded by
    // whitespace with a non-empty type before it.
    size_t name_start = label.size();
    while (name_start > 0 &&
           (std::isalnum(static_cast<unsigned char>(label[name_start - 1])) || label[name_start - 1] == '_')) {
        name_start--;
    }
    if (name_start < label.size() && name_start > 0) {
        size_t ws_start = name_start;
        while (ws_start > 0 && std::isspace(static_cast<unsigned char>(label[ws_start - 1]))) ws_start--;
        if (ws_start < name_start) {
            std::string ptype = label.substr(0, ws_start);
            if (!ptype.empty()) return {label.substr(name_start), ptype, true};
        }
    }
    return {label, "", false};
}

// mep_doc_return_type's own port: best-effort scrape of the trailing
// "-> Type" (python/rust) or ": Type" (typescript) after the first ')'
// that's immediately (modulo whitespace) followed by one of those tokens.
/**
 * @brief Scrapes the best-effort return type following the first ')' immediately (modulo whitespace) followed by a given token, such as "->" or ":".
 * @param sig Full signature text to scan.
 * @param token The token expected right after ')' (e.g. "->" or ":").
 * @return The trimmed return-type text, or "" if the token wasn't found after any ')'.
 */
std::string DocReturnTypeAfterToken(const std::string &sig, const std::string &token) {
    for (size_t i = 0; i < sig.size(); i++) {
        if (sig[i] != ')') continue;
        size_t p = i + 1;
        while (p < sig.size() && std::isspace(static_cast<unsigned char>(sig[p]))) p++;
        if (sig.compare(p, token.size(), token) == 0) {
            p += token.size();
            while (p < sig.size() && std::isspace(static_cast<unsigned char>(sig[p]))) p++;
            size_t end = sig.size();
            while (end > p && std::isspace(static_cast<unsigned char>(sig[end - 1]))) end--;
            if (end > p) return sig.substr(p, end - p);
        }
    }
    return "";
}

/**
 * @brief Best-effort return-type scrape trying the "->" (python/rust) convention first, then ":" (typescript).
 * @param sig Full signature text to scan.
 * @return Whether a return type was found, paired with the scraped type text (empty if not found).
 */
std::pair<bool, std::string> DocReturnType(const std::string &sig) {
    std::string r = DocReturnTypeAfterToken(sig, "->");
    if (!r.empty()) return {true, r};
    r = DocReturnTypeAfterToken(sig, ":");
    if (!r.empty()) return {true, r};
    return {false, ""};
}

// mep_doc_params_from_signature's own port, operating on the Json form
// of an LSP SignatureInformation object (`active`, already unwrapped from
// the JSON-RPC response by the still-Lua caller).
/**
 * @brief Parses the parameter list out of an LSP SignatureInformation JSON object's active signature, resolving each parameter's label (either a plain string or a [start,end] offset pair into the signature label) and splitting it into name/type.
 * @param active The JSON SignatureInformation object.
 * @return The parsed parameters, in declaration order; parameters with no recoverable label text are omitted.
 */
std::vector<DocSigParam> DocParamsFromSignature(const Json &active) {
    std::string label = active.get("label").as_string();
    std::vector<DocSigParam> params;
    const Json &parameters = active.get("parameters");
    if (!parameters.is_array()) return params;
    for (const Json &p : parameters.items()) {
        const Json &plabel = p.get("label");
        std::string ptext;
        bool have_text = false;
        if (plabel.is_string()) {
            ptext = plabel.as_string();
            have_text = true;
        } else if (plabel.is_array() && plabel.items().size() >= 2) {
            int start = std::max(0, plabel.items()[0].as_int(0));
            int end = std::min(static_cast<int>(label.size()), plabel.items()[1].as_int(static_cast<int>(label.size())));
            if (end > start) {
                ptext = label.substr(static_cast<size_t>(start), static_cast<size_t>(end - start));
                have_text = true;
            }
        }
        if (have_text && !ptext.empty()) params.push_back(SplitDocParam(ptext));
    }
    return params;
}
}  // namespace

// mep.docs_signature_info(active, sig) -> label, params, ret: given an
// LSP SignatureInformation object (`active`) and the syntactic-fallback
// signature text (`sig`), returns the label to use (active.label if
// non-empty, else `sig`), the parsed parameter list (array of
// {name=, type=}, type nil when none was recoverable), and the
// best-effort return type scraped off the label (nil if none found) --
// kBuiltinDocs' own mep_doc_params_from_signature + mep_doc_return_type +
// the label-fallback line that used to precede them (main.cpp), now all
// in one call.
/**
 * @brief Implements mep.docs_signature_info(active, sig): given an LSP SignatureInformation object and a syntactic-fallback signature string, returns the label to display, the parsed parameter list, and a best-effort scraped return type.
 * @param L Lua state; arg 1 is the LSP SignatureInformation table, arg 2 the fallback signature text.
 * @return Number of values pushed (3: label string, params array of {name=, type=}, return type string or nil).
 */
int l_docs_signature_info(lua_State *L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    const char *sig = luaL_checkstring(L, 2);
    Json active = LuaToJson(L, 1);
    std::string active_label = active.get("label").as_string();
    std::string label = !active_label.empty() ? active_label : sig;

    std::vector<DocSigParam> params = DocParamsFromSignature(active);
    std::pair<bool, std::string> ret = DocReturnType(label);

    lua_pushlstring(L, label.data(), label.size());
    lua_createtable(L, static_cast<int>(params.size()), 0);
    for (size_t i = 0; i < params.size(); i++) {
        lua_createtable(L, 0, 2);
        lua_pushlstring(L, params[i].name.data(), params[i].name.size());
        lua_setfield(L, -2, "name");
        if (params[i].has_type) {
            lua_pushlstring(L, params[i].type.data(), params[i].type.size());
        } else {
            lua_pushnil(L);
        }
        lua_setfield(L, -2, "type");
        lua_rawseti(L, -2, static_cast<int>(i + 1));
    }
    if (ret.first) {
        lua_pushlstring(L, ret.second.data(), ret.second.size());
    } else {
        lua_pushnil(L);
    }
    return 3;
}

// mep.picker_preview_file(path, max_lines, visual?): see Editor::PreviewFile.
/**
 * @brief Implements mep.picker_preview_file(path, max_lines): loads a file's leading lines into the picker's preview column.
 * @param L Lua state; arg 1 is the file path, optional arg 2 the maximum line count (default 40).
 * @return Number of values pushed (0).
 */
int l_picker_preview_file(lua_State *L) {
    const char *path = luaL_checkstring(L, 1);
    int max_lines = static_cast<int>(luaL_optinteger(L, 2, 40));
    GetEditor(L)->PreviewFile(path, max_lines, lua_toboolean(L, 3));
    return 0;
}

// mep.tree_build_rows(root, expanded_list, show_hidden, ignored_list) ->
// array of {path=, name=, is_dir=, depth=, expanded=}: see
// Editor::BuildFileTreeRows. `expanded_list`/`ignored_list` are plain
// arrays of path strings (the caller's own mep_tree_expanded/
// mep_tree_ignored tables, flattened via `for k in pairs(t) do ... end`
// since Lua set-membership tables aren't naturally iterable as C arrays).
/**
 * @brief Implements mep.tree_build_rows(root, expanded_list, show_hidden, ignored_list): builds the flattened row list for the file-tree sidebar.
 * @param L Lua state; arg 1 is the root directory, arg 2 an array of expanded directory paths, arg 3 whether to show hidden entries, arg 4 an array of ignored paths.
 * @return Number of values pushed (1: the array of {path=, name=, is_dir=, depth=, expanded=} rows).
 */
int l_tree_build_rows(lua_State *L) {
    const char *root = luaL_checkstring(L, 1);
    luaL_checktype(L, 2, LUA_TTABLE);
    bool show_hidden = lua_toboolean(L, 3);
    luaL_checktype(L, 4, LUA_TTABLE);

    std::vector<std::string> expanded;
    lua_Integer n = static_cast<lua_Integer>(lua_rawlen(L, 2));
    for (lua_Integer i = 1; i <= n; i++) {
        lua_rawgeti(L, 2, i);
        if (lua_isstring(L, -1)) expanded.emplace_back(lua_tostring(L, -1));
        lua_pop(L, 1);
    }
    std::vector<std::string> ignored;
    n = static_cast<lua_Integer>(lua_rawlen(L, 4));
    for (lua_Integer i = 1; i <= n; i++) {
        lua_rawgeti(L, 4, i);
        if (lua_isstring(L, -1)) ignored.emplace_back(lua_tostring(L, -1));
        lua_pop(L, 1);
    }

    std::vector<Editor::FileTreeRow> rows = GetEditor(L)->BuildFileTreeRows(root, expanded, show_hidden, ignored);
    lua_createtable(L, static_cast<int>(rows.size()), 0);
    for (size_t i = 0; i < rows.size(); i++) {
        lua_createtable(L, 0, 5);
        lua_pushlstring(L, rows[i].full_path.data(), rows[i].full_path.size());
        lua_setfield(L, -2, "path");
        lua_pushlstring(L, rows[i].name.data(), rows[i].name.size());
        lua_setfield(L, -2, "name");
        lua_pushboolean(L, rows[i].is_dir);
        lua_setfield(L, -2, "is_dir");
        lua_pushinteger(L, rows[i].depth);
        lua_setfield(L, -2, "depth");
        lua_pushboolean(L, rows[i].expanded);
        lua_setfield(L, -2, "expanded");
        lua_rawseti(L, -2, static_cast<int>(i + 1));
    }
    return 1;
}

// mep.project_readme_path(dir) -> path or nil: see Editor::ProjectReadmePath.
/**
 * @brief Implements mep.project_readme_path(dir): finds a directory's README file, if any.
 * @param L Lua state; arg 1 is the directory path.
 * @return Number of values pushed (1: the README path, or nil if none was found).
 */
int l_project_readme_path(lua_State *L) {
    const char *dir = luaL_checkstring(L, 1);
    std::string path = GetEditor(L)->ProjectReadmePath(dir);
    if (path.empty()) {
        lua_pushnil(L);
    } else {
        lua_pushlstring(L, path.data(), path.size());
    }
    return 1;
}

// mep.colorize(): see Editor::Colorize. Bound directly, no wrapper.
/**
 * @brief Implements mep.colorize(): re-runs syntax highlighting for the current buffer.
 * @param L Lua state.
 * @return Number of values pushed (0).
 */
int l_colorize(lua_State *L) {
    GetEditor(L)->Colorize();
    return 0;
}

// mep.url_under_cursor() -> string or nil: see Editor::UrlUnderCursor.
// Bound directly, no wrapper.
/**
 * @brief Implements mep.url_under_cursor(): returns the URL under the cursor, if any.
 * @param L Lua state.
 * @return Number of values pushed (1: the URL string, or nil if the cursor isn't over one).
 */
int l_url_under_cursor(lua_State *L) {
    std::string url = GetEditor(L)->UrlUnderCursor();
    if (url.empty()) {
        lua_pushnil(L);
    } else {
        lua_pushlstring(L, url.data(), url.size());
    }
    return 1;
}

// mep.list_urls_scan() -> array of URL strings: see Editor::ListUrls.
// kBuiltinTextTools' own mep.list_urls (main.cpp) wraps this with the
// picker.
/**
 * @brief Implements mep.list_urls_scan(): scans the current buffer for URLs.
 * @param L Lua state.
 * @return Number of values pushed (1: the array of URL strings found).
 */
int l_list_urls_scan(lua_State *L) {
    std::vector<std::string> urls = GetEditor(L)->ListUrls();
    lua_createtable(L, static_cast<int>(urls.size()), 0);
    for (size_t i = 0; i < urls.size(); i++) {
        lua_pushlstring(L, urls[i].data(), urls[i].size());
        lua_rawseti(L, -2, static_cast<int>(i + 1));
    }
    return 1;
}

namespace {
// SGR (Select Graphic Rendition) color codes -> mep highlight group --
// mep_ansi_sgr_hl's own port (kBuiltinRun, main.cpp).
/**
 * @brief Maps an SGR (Select Graphic Rendition) color code to the matching mep highlight group name.
 * @param code SGR parameter code (e.g. 31 or 91 for red).
 * @return The highlight group name, or nullptr if the code isn't a recognized color.
 */
const char *AnsiSgrHl(int code) {
    switch (code) {
        case 31:
        case 91:
            return "Red";
        case 32:
        case 92:
            return "Green";
        case 33:
        case 93:
            return "Yellow";
        case 34:
        case 94:
            return "Blue";
        case 35:
        case 95:
            return "Purple";
        case 36:
        case 96:
            return "Cyan";
        default:
            return nullptr;
    }
}

struct AnsiSpan {
    int row;  // 1-indexed
    int col_start;
    int col_end;
    std::string hl;
};

struct AnsiRenderResult {
    std::vector<std::string> lines;  // lines[0] is Lua's lines[1], etc.
    std::vector<AnsiSpan> spans;
};

// mep_ansi_render's own port: re-parses a raw accumulated output byte
// stream into plain lines + SGR color-span decorations every call (same
// "re-parse from scratch, not incremental" choice the original made --
// see kBuiltinRun's own header comment on why). Only `m` (SGR) escape
// sequences are interpreted; every other CSI sequence is skipped over
// (consumed, not rendered) -- this is color-only handling, not a real
// cursor-addressable terminal grid.
/**
 * @brief Re-parses a raw accumulated terminal output byte stream into plain lines plus SGR color-span decorations; only 'm' (SGR) escape sequences are interpreted, every other CSI sequence is consumed but ignored.
 * @param raw Raw output bytes to parse, potentially containing ANSI escape sequences.
 * @return The split lines and the color spans found over them.
 */
AnsiRenderResult AnsiRender(const std::string &raw) {
    AnsiRenderResult result;
    result.lines.emplace_back();
    int row = 1;
    bool has_hl = false;
    std::string cur_hl;
    int span_start = -1;  // -1 = no open span
    /**
     * @brief Closes the currently open highlight span (if any) at a given end column, appending it to the result's span list.
     * @param end_col Column at which the open span ends.
     */
    auto close_span = [&](int end_col) {
        if (has_hl && span_start >= 0) result.spans.push_back({row, span_start, end_col, cur_hl});
        span_start = -1;
    };
    size_t i = 0;
    const size_t n = raw.size();
    while (i < n) {
        char c = raw[i];
        if (c == '\x1b' && i + 1 < n && raw[i + 1] == '[') {
            size_t seq_end = i + 2;
            while (seq_end < n && !std::isalpha(static_cast<unsigned char>(raw[seq_end]))) seq_end++;
            if (seq_end >= n) break;  // no terminating letter -- matches "if not seq_end then break"
            std::string params = raw.substr(i + 2, seq_end - (i + 2));
            char cmd = raw[seq_end];
            if (cmd == 'm') {
                close_span(static_cast<int>(result.lines[static_cast<size_t>(row - 1)].size()) + 1);
                bool new_has_hl = has_hl;
                std::string new_hl = cur_hl;
                std::string with_sep = params + ";";
                size_t seg_start = 0;
                for (size_t p = 0; p < with_sep.size(); p++) {
                    if (with_sep[p] != ';') continue;
                    std::string code = with_sep.substr(seg_start, p - seg_start);
                    seg_start = p + 1;
                    bool all_digits = !code.empty();
                    for (char ch : code) {
                        if (!std::isdigit(static_cast<unsigned char>(ch))) {
                            all_digits = false;
                            break;
                        }
                    }
                    if (code.empty() || code == "0") {
                        new_has_hl = false;
                        new_hl.clear();
                    } else if (all_digits) {
                        // Malformed (non-digit) codes are skipped -- keeps
                        // whatever new_hl already was, same as Lua's own
                        // `mep_ansi_sgr_hl(code) or new_hl` for an
                        // unrecognized-but-numeric code; a non-numeric
                        // code can't happen from `tonumber` in the
                        // original (it'd just yield nil, same
                        // fall-through) so this mirrors it defensively
                        // instead of risking a parse throw.
                        const char *hl = AnsiSgrHl(std::stoi(code));
                        if (hl) {
                            new_has_hl = true;
                            new_hl = hl;
                        }
                    }
                }
                has_hl = new_has_hl;
                cur_hl = new_hl;
                if (has_hl) span_start = static_cast<int>(result.lines[static_cast<size_t>(row - 1)].size()) + 1;
            }
            i = seq_end + 1;
        } else if (c == '\n') {
            close_span(static_cast<int>(result.lines[static_cast<size_t>(row - 1)].size()) + 1);
            row++;
            result.lines.emplace_back();
            if (has_hl) span_start = 1;
            i++;
        } else if (c == '\r') {
            i++;
        } else {
            result.lines[static_cast<size_t>(row - 1)] += c;
            i++;
        }
    }
    close_span(static_cast<int>(result.lines[static_cast<size_t>(row - 1)].size()) + 1);
    return result;
}
}  // namespace

// mep.ansi_render(raw) -> lines, spans: see AnsiRender above.
// kBuiltinRun's own mep_term_redraw (main.cpp) feeds `spans` straight
// into mep.buffer_deco_add, same {row=, col_start=, col_end=, hl=} shape
// mep_ansi_render always returned.
/**
 * @brief Implements mep.ansi_render(raw): parses raw terminal output into plain lines and SGR color-highlight spans.
 * @param L Lua state; arg 1 is the raw output text.
 * @return Number of values pushed (2: the array of lines, and the array of {row=, col_start=, col_end=, hl=} spans).
 */
int l_ansi_render(lua_State *L) {
    const char *raw = luaL_checkstring(L, 1);
    AnsiRenderResult result = AnsiRender(raw);
    lua_createtable(L, static_cast<int>(result.lines.size()), 0);
    for (size_t k = 0; k < result.lines.size(); k++) {
        lua_pushlstring(L, result.lines[k].data(), result.lines[k].size());
        lua_rawseti(L, -2, static_cast<int>(k + 1));
    }
    lua_createtable(L, static_cast<int>(result.spans.size()), 0);
    for (size_t k = 0; k < result.spans.size(); k++) {
        lua_createtable(L, 0, 4);
        lua_pushinteger(L, result.spans[k].row);
        lua_setfield(L, -2, "row");
        lua_pushinteger(L, result.spans[k].col_start);
        lua_setfield(L, -2, "col_start");
        lua_pushinteger(L, result.spans[k].col_end);
        lua_setfield(L, -2, "col_end");
        lua_pushlstring(L, result.spans[k].hl.data(), result.spans[k].hl.size());
        lua_setfield(L, -2, "hl");
        lua_rawseti(L, -2, static_cast<int>(k + 1));
    }
    return 2;
}

namespace {
// mep_leetcode_html_to_text's own gsub('<[bB][rR]%s*/?>', '\n') port:
// <br>/<br/>/<br />/<BR> etc, replaced with a newline.
/**
 * @brief Replaces every <br>, <br/>, <br />, or <BR> style tag with a newline.
 * @param s Input HTML text.
 * @return The text with <br> tag variants replaced by '\n'.
 */
std::string StripBrTags(const std::string &s) {
    std::string out;
    size_t i = 0;
    while (i < s.size()) {
        if (s[i] == '<' && i + 2 < s.size() && (s[i + 1] == 'b' || s[i + 1] == 'B') &&
            (s[i + 2] == 'r' || s[i + 2] == 'R')) {
            size_t j = i + 3;
            while (j < s.size() && std::isspace(static_cast<unsigned char>(s[j]))) j++;
            if (j < s.size() && s[j] == '/') j++;
            if (j < s.size() && s[j] == '>') {
                out += '\n';
                i = j + 1;
                continue;
            }
        }
        out += s[i];
        i++;
    }
    return out;
}

// gsub('</%a+>', '\n') port: any closing tag replaced with a newline.
/**
 * @brief Replaces every HTML closing tag (e.g. </p>) with a newline.
 * @param s Input HTML text.
 * @return The text with closing tags replaced by '\n'.
 */
std::string StripClosingTags(const std::string &s) {
    std::string out;
    size_t i = 0;
    while (i < s.size()) {
        if (s[i] == '<' && i + 1 < s.size() && s[i + 1] == '/') {
            size_t j = i + 2;
            size_t letters_start = j;
            while (j < s.size() && std::isalpha(static_cast<unsigned char>(s[j]))) j++;
            if (j > letters_start && j < s.size() && s[j] == '>') {
                out += '\n';
                i = j + 1;
                continue;
            }
        }
        out += s[i];
        i++;
    }
    return out;
}

// gsub('<[^>]*>', '') port: every remaining tag stripped entirely.
/**
 * @brief Strips every remaining HTML tag from the text entirely.
 * @param s Input HTML text.
 * @return The text with all tags removed.
 */
std::string StripAnyTags(const std::string &s) {
    std::string out;
    size_t i = 0;
    while (i < s.size()) {
        if (s[i] == '<') {
            size_t j = i + 1;
            while (j < s.size() && s[j] != '>') j++;
            if (j < s.size() && s[j] == '>') {
                i = j + 1;
                continue;
            }
        }
        out += s[i];
        i++;
    }
    return out;
}

/**
 * @brief Replaces every non-overlapping literal occurrence of a substring with another string.
 * @param s Input string (taken by value so it can be mutated and returned).
 * @param from Substring to search for.
 * @param to Replacement text.
 * @return The string with every occurrence of `from` replaced by `to`.
 */
std::string ReplaceAllLiteral(std::string s, const std::string &from, const std::string &to) {
    size_t pos = 0;
    while ((pos = s.find(from, pos)) != std::string::npos) {
        s.replace(pos, from.size(), to);
        pos += to.size();
    }
    return s;
}

// mep_leetcode_html_to_text's own port: a rough HTML -> plain-text pass
// over LeetCode's `content` field (kBuiltinLeetcode, main.cpp) -- not a
// real HTML parser, good enough for a read-only problem statement, not
// meant to round-trip. The three tag-stripping passes and six entity
// decodes run in the exact same sequential order the original's chained
// gsub calls did (order matters here -- e.g. &amp;lt; decoding to &lt;
// only happens *after* the &lt; pass already ran, so it's deliberately
// left as literal "&lt;" in the output, not further decoded to "<").
/**
 * @brief Converts a LeetCode problem's HTML `content` field into plain-text lines via a rough sequential tag-strip and entity-decode pass (not a real HTML parser).
 * @param html Raw HTML content to convert.
 * @return The resulting plain-text lines with leading/trailing blank lines trimmed.
 */
std::vector<std::string> LeetcodeHtmlToText(const std::string &html) {
    std::string text = StripBrTags(html);
    text = StripClosingTags(text);
    text = StripAnyTags(text);
    text = ReplaceAllLiteral(text, "&lt;", "<");
    text = ReplaceAllLiteral(text, "&gt;", ">");
    text = ReplaceAllLiteral(text, "&amp;", "&");
    text = ReplaceAllLiteral(text, "&nbsp;", " ");
    text = ReplaceAllLiteral(text, "&quot;", "\"");
    text = ReplaceAllLiteral(text, "&#39;", "'");

    std::vector<std::string> out;
    std::string with_nl = text + "\n";
    size_t start = 0;
    for (size_t p = 0; p < with_nl.size(); p++) {
        if (with_nl[p] != '\n') continue;
        std::string line = with_nl.substr(start, p - start);
        start = p + 1;
        size_t a = 0, b = line.size();
        while (a < b && std::isspace(static_cast<unsigned char>(line[a]))) a++;
        while (b > a && std::isspace(static_cast<unsigned char>(line[b - 1]))) b--;
        std::string trimmed = line.substr(a, b - a);
        bool prev_nonempty = !out.empty() && !out.back().empty();
        if (!trimmed.empty() || prev_nonempty) out.push_back(trimmed);
    }
    while (!out.empty() && out.front().empty()) out.erase(out.begin());
    while (!out.empty() && out.back().empty()) out.pop_back();
    return out;
}
}  // namespace

// mep.leetcode_html_to_text(html) -> array of plain-text lines: see
// LeetcodeHtmlToText above.
/**
 * @brief Implements mep.leetcode_html_to_text(html): converts LeetCode problem HTML into an array of plain-text lines.
 * @param L Lua state; arg 1 is the HTML string (defaults to "" if omitted).
 * @return Number of values pushed (1: the array of plain-text lines).
 */
int l_leetcode_html_to_text(lua_State *L) {
    const char *html = luaL_optstring(L, 1, "");
    std::vector<std::string> lines = LeetcodeHtmlToText(html);
    lua_createtable(L, static_cast<int>(lines.size()), 0);
    for (size_t i = 0; i < lines.size(); i++) {
        lua_pushlstring(L, lines[i].data(), lines[i].size());
        lua_rawseti(L, -2, static_cast<int>(i + 1));
    }
    return 1;
}

namespace {
// Reads the current value of mep.org_todo_keywords (a Lua-configurable
// global array, default {'TODO','DOING','DONE'} set by kBuiltinOrg) --
// mep_org_parse_headline's own implicit dependency, read fresh here
// rather than passed as a parameter since every one of its ~80 call
// sites calls it with just a line, matching the original Lua closure's
// own signature exactly.
/**
 * @brief Reads the current value of the Lua global mep.org_todo_keywords, the configurable list of org TODO state words.
 * @param L Lua state to read the global from.
 * @return The configured TODO keywords, or an empty vector if mep/mep.org_todo_keywords is missing or not a table.
 */
std::vector<std::string> ReadOrgTodoKeywords(lua_State *L) {
    std::vector<std::string> kws;
    lua_getglobal(L, "mep");
    if (lua_istable(L, -1)) {
        lua_getfield(L, -1, "org_todo_keywords");
        if (lua_istable(L, -1)) {
            lua_Integer n = static_cast<lua_Integer>(lua_rawlen(L, -1));
            for (lua_Integer i = 1; i <= n; i++) {
                lua_rawgeti(L, -1, i);
                if (lua_isstring(L, -1)) kws.emplace_back(lua_tostring(L, -1));
                lua_pop(L, 1);
            }
        }
        lua_pop(L, 1);
    }
    lua_pop(L, 1);
    return kws;
}

/**
 * @brief Pushes an OrgHeadlineParse result onto the Lua stack as a {level=,todo=,priority=,title=,tags=} table, or nil if it isn't a headline.
 * @param L Lua state to push onto.
 * @param h Parsed headline result to convert.
 */
void PushOrgHeadlineParse(lua_State *L, const OrgHeadlineParse &h) {
    if (!h.is_headline) {
        lua_pushnil(L);
        return;
    }
    lua_createtable(L, 0, 5);
    lua_pushinteger(L, h.level);
    lua_setfield(L, -2, "level");
    if (h.has_todo) {
        lua_pushlstring(L, h.todo.data(), h.todo.size());
    } else {
        lua_pushnil(L);
    }
    lua_setfield(L, -2, "todo");
    if (h.has_priority) {
        lua_pushlstring(L, h.priority.data(), h.priority.size());
    } else {
        lua_pushnil(L);
    }
    lua_setfield(L, -2, "priority");
    lua_pushlstring(L, h.title.data(), h.title.size());
    lua_setfield(L, -2, "title");
    if (h.has_tags) {
        lua_pushlstring(L, h.tags.data(), h.tags.size());
    } else {
        lua_pushnil(L);
    }
    lua_setfield(L, -2, "tags");
}
}  // namespace

// mep_org_parse_headline(line) -> {level=,todo=,priority=,title=,tags=}
// or nil: see ParseOrgHeadline (editor.h/.cpp). Registered as a *bare
// global* (lua_register, not the mep.* table) -- see editor.h's own
// comment on OrgHeadlineParse for why.
/**
 * @brief Implements the bare global mep_org_parse_headline(line): parses an org headline into its components.
 * @param L Lua state; arg 1 is the line text to parse.
 * @return Number of values pushed (1: a {level=,todo=,priority=,title=,tags=} table, or nil if the line isn't a headline).
 */
int l_org_parse_headline_global(lua_State *L) {
    const char *line = luaL_checkstring(L, 1);
    std::vector<std::string> kws = ReadOrgTodoKeywords(L);
    PushOrgHeadlineParse(L, ParseOrgHeadline(line, kws));
    return 1;
}

// mep_org_current_headline_row([row]) -> row or nil: see
// Editor::OrgCurrentHeadlineRow. Bare global, same reason.
/**
 * @brief Implements the bare global mep_org_current_headline_row([row]): finds the nearest headline row at or above the given/current row.
 * @param L Lua state; optional arg 1 is the row to search from (defaults to 0, meaning the current cursor row).
 * @return Number of values pushed (1: the headline row number, or nil if none was found).
 */
int l_org_current_headline_row_global(lua_State *L) {
    int row = static_cast<int>(luaL_optinteger(L, 1, 0));
    std::vector<std::string> kws = ReadOrgTodoKeywords(L);
    int r = GetEditor(L)->OrgCurrentHeadlineRow(row, kws);
    if (r <= 0) {
        lua_pushnil(L);
    } else {
        lua_pushinteger(L, r);
    }
    return 1;
}

// mep_org_subtree_end(row) -> row: see Editor::OrgSubtreeEnd. Bare
// global, same reason.
/**
 * @brief Implements the bare global mep_org_subtree_end(row): finds the last row belonging to the subtree rooted at a headline row.
 * @param L Lua state; arg 1 is the headline row.
 * @return Number of values pushed (1: the subtree's last row number).
 */
int l_org_subtree_end_global(lua_State *L) {
    int row = static_cast<int>(luaL_checkinteger(L, 1));
    std::vector<std::string> kws = ReadOrgTodoKeywords(L);
    lua_pushinteger(L, GetEditor(L)->OrgSubtreeEnd(row, kws));
    return 1;
}

// mep.org_clock_in()/mep.org_clock_out(): see Editor::OrgClockIn/OrgClockOut.
/**
 * @brief Implements mep.org_clock_in(): starts an org clock entry at the current headline.
 * @param L Lua state.
 * @return Number of values pushed (0).
 */
int l_org_clock_in(lua_State *L) {
    GetEditor(L)->OrgClockIn();
    return 0;
}

/**
 * @brief Implements mep.org_clock_out(): stops the currently running org clock entry.
 * @param L Lua state.
 * @return Number of values pushed (0).
 */
int l_org_clock_out(lua_State *L) {
    GetEditor(L)->OrgClockOut();
    return 0;
}

// mep.org_clock_table_items() -> array of "indent+title  H:MM" strings:
// see Editor::OrgClockTableItems. kBuiltinOrgClock's own
// mep.org_clock_table() is a thin wrapper feeding this into
// mep.picker_open (which needs a Lua callback ref, so stays Lua glue).
/**
 * @brief Implements mep.org_clock_table_items(): builds the list of clocked-time entries for the buffer.
 * @param L Lua state.
 * @return Number of values pushed (1: the array of "indent+title  H:MM" strings).
 */
int l_org_clock_table_items(lua_State *L) {
    std::vector<std::string> items = GetEditor(L)->OrgClockTableItems();
    lua_createtable(L, static_cast<int>(items.size()), 0);
    for (size_t i = 0; i < items.size(); i++) {
        lua_pushlstring(L, items[i].data(), items[i].size());
        lua_rawseti(L, -2, static_cast<int>(i + 1));
    }
    return 1;
}

// mep.org_property_get(row, key) -> value or nil: see Editor::OrgPropertyGet.
// row may be nil/0 ("use the nearest headline at/above the cursor").
/**
 * @brief Implements mep.org_property_get(row, key): reads an org property drawer value from a headline.
 * @param L Lua state; arg 1 is the headline row (0/nil for the nearest headline at/above the cursor), arg 2 is the property key.
 * @return Number of values pushed (1: the property value, or nil if not set).
 */
int l_org_property_get(lua_State *L) {
    int row = static_cast<int>(luaL_optinteger(L, 1, 0));
    const char *key = luaL_checkstring(L, 2);
    std::vector<std::string> kws = ReadOrgTodoKeywords(L);
    std::pair<bool, std::string> result = GetEditor(L)->OrgPropertyGet(row, key, kws);
    if (!result.first) {
        lua_pushnil(L);
    } else {
        lua_pushlstring(L, result.second.data(), result.second.size());
    }
    return 1;
}

// mep.org_property_set(row, key, value): see Editor::OrgPropertySet.
/**
 * @brief Implements mep.org_property_set(row, key, value): writes an org property drawer value on a headline.
 * @param L Lua state; arg 1 is the headline row (0/nil for the nearest headline), arg 2 is the property key, arg 3 is the value to set.
 * @return Number of values pushed (0).
 */
int l_org_property_set(lua_State *L) {
    int row = static_cast<int>(luaL_optinteger(L, 1, 0));
    const char *key = luaL_checkstring(L, 2);
    const char *value = luaL_checkstring(L, 3);
    std::vector<std::string> kws = ReadOrgTodoKeywords(L);
    GetEditor(L)->OrgPropertySet(row, key, value, kws);
    return 0;
}

// mep.org_property_remove(row, key): see Editor::OrgPropertyRemove.
/**
 * @brief Implements mep.org_property_remove(row, key): removes a property from a headline's property drawer.
 * @param L Lua state; arg 1 is the headline row (0/nil for the nearest headline), arg 2 is the property key to remove.
 * @return Number of values pushed (0).
 */
int l_org_property_remove(lua_State *L) {
    int row = static_cast<int>(luaL_optinteger(L, 1, 0));
    const char *key = luaL_checkstring(L, 2);
    std::vector<std::string> kws = ReadOrgTodoKeywords(L);
    GetEditor(L)->OrgPropertyRemove(row, key, kws);
    return 0;
}

// mep.org_drill_grade(row, quality): see Editor::OrgDrillGrade.
/**
 * @brief Implements mep.org_drill_grade(row, quality): records a spaced-repetition drill grade against a headline.
 * @param L Lua state; arg 1 is the headline row, arg 2 is the recall quality score.
 * @return Number of values pushed (0).
 */
int l_org_drill_grade(lua_State *L) {
    int row = static_cast<int>(luaL_checkinteger(L, 1));
    int quality = static_cast<int>(luaL_checkinteger(L, 2));
    std::vector<std::string> kws = ReadOrgTodoKeywords(L);
    GetEditor(L)->OrgDrillGrade(row, quality, kws);
    return 0;
}

// mep.org_agenda_expand_glob(pattern) -> array of paths: see
// Editor::OrgAgendaExpandGlob.
/**
 * @brief Implements mep.org_agenda_expand_glob(pattern): expands a glob pattern into matching agenda file paths.
 * @param L Lua state; arg 1 is the glob pattern.
 * @return Number of values pushed (1: the array of matching file paths).
 */
int l_org_agenda_expand_glob(lua_State *L) {
    const char *pattern = luaL_checkstring(L, 1);
    std::vector<std::string> results = GetEditor(L)->OrgAgendaExpandGlob(pattern);
    lua_createtable(L, static_cast<int>(results.size()), 0);
    for (size_t i = 0; i < results.size(); i++) {
        lua_pushlstring(L, results[i].data(), results[i].size());
        lua_rawseti(L, -2, static_cast<int>(i + 1));
    }
    return 1;
}

// mep.org_agenda_scan_lines(lines, path) -> array of
// {file=,line=,todo=,title=,tags=,priority=,scheduled=,deadline=}: see
// Editor::OrgAgendaScanLines.
/**
 * @brief Implements mep.org_agenda_scan_lines(lines, path): scans a set of lines for org agenda entries (headlines with TODO/scheduling info).
 * @param L Lua state; arg 1 is a Lua array of line strings, arg 2 is the source file path to attach to each entry.
 * @return Number of values pushed (1: the array of {file=,line=,todo=,title=,tags=,priority=,scheduled=,deadline=} tables).
 */
int l_org_agenda_scan_lines(lua_State *L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    const char *path = luaL_checkstring(L, 2);
    std::vector<std::string> lines;
    lua_Integer n = static_cast<lua_Integer>(lua_rawlen(L, 1));
    for (lua_Integer i = 1; i <= n; i++) {
        lua_rawgeti(L, 1, i);
        lines.emplace_back(luaL_optstring(L, -1, ""));
        lua_pop(L, 1);
    }
    std::vector<std::string> kws = ReadOrgTodoKeywords(L);
    std::vector<Editor::OrgAgendaEntry> entries = GetEditor(L)->OrgAgendaScanLines(lines, path, kws);
    lua_createtable(L, static_cast<int>(entries.size()), 0);
    for (size_t i = 0; i < entries.size(); i++) {
        const Editor::OrgAgendaEntry &e = entries[i];
        lua_createtable(L, 0, 8);
        lua_pushlstring(L, e.file.data(), e.file.size());
        lua_setfield(L, -2, "file");
        lua_pushinteger(L, e.line);
        lua_setfield(L, -2, "line");
        if (e.has_todo) {
            lua_pushlstring(L, e.todo.data(), e.todo.size());
        } else {
            lua_pushnil(L);
        }
        lua_setfield(L, -2, "todo");
        lua_pushlstring(L, e.title.data(), e.title.size());
        lua_setfield(L, -2, "title");
        if (e.has_tags) {
            lua_pushlstring(L, e.tags.data(), e.tags.size());
        } else {
            lua_pushnil(L);
        }
        lua_setfield(L, -2, "tags");
        if (e.has_priority) {
            lua_pushlstring(L, e.priority.data(), e.priority.size());
        } else {
            lua_pushnil(L);
        }
        lua_setfield(L, -2, "priority");
        if (e.has_scheduled) {
            lua_pushlstring(L, e.scheduled.data(), e.scheduled.size());
        } else {
            lua_pushnil(L);
        }
        lua_setfield(L, -2, "scheduled");
        if (e.has_deadline) {
            lua_pushlstring(L, e.deadline.data(), e.deadline.size());
        } else {
            lua_pushnil(L);
        }
        lua_setfield(L, -2, "deadline");
        lua_rawseti(L, -2, static_cast<int>(i + 1));
    }
    return 1;
}

// mep.org_capture_expand_template(tmpl) -> expanded string: see
// Editor::OrgExpandCaptureTemplate. (kBuiltinOrgCapture's own
// mep_org_expand_template port -- named differently to avoid colliding
// with kBuiltinOrg's unrelated mep.org_expand_template, the "<s Tab"
// easy-templates command.)
/**
 * @brief Implements mep.org_capture_expand_template(tmpl): expands %-escapes in an org capture template string.
 * @param L Lua state; arg 1 is the template string.
 * @return Number of values pushed (1: the expanded string).
 */
int l_org_expand_capture_template(lua_State *L) {
    const char *tmpl = luaL_checkstring(L, 1);
    std::string expanded = GetEditor(L)->OrgExpandCaptureTemplate(tmpl);
    lua_pushlstring(L, expanded.data(), expanded.size());
    return 1;
}

// mep.org_refile_move(target_row) -> new cursor row or nil: see
// Editor::OrgRefileMove.
/**
 * @brief Implements mep.org_refile_move(target_row): moves the current subtree under a target headline.
 * @param L Lua state; arg 1 is the row of the destination headline.
 * @return Number of values pushed (1: the new cursor row, or nil if the move failed).
 */
int l_org_refile_move(lua_State *L) {
    int target_row = static_cast<int>(luaL_checkinteger(L, 1));
    std::vector<std::string> kws = ReadOrgTodoKeywords(L);
    int dest = GetEditor(L)->OrgRefileMove(target_row, kws);
    if (dest <= 0) {
        lua_pushnil(L);
    } else {
        lua_pushinteger(L, dest);
    }
    return 1;
}

// mep.org_literal_spans() -> {{row=,col_start=,col_end=}, ...}: the
// current buffer's literal (non-prose) spans -- see OrgLiteralSpans
// (org_doc.h) for what counts as one. Empty for a buffer that is not an
// org file, so a caller needs no filetype test of its own.
// An optional set of rows ({[row]=true, ...}, 1-based) limits the answer
// to those rows: the spell checker asks only about rows with a misspelling,
// and a table per literal span of a large document was most of its pass.
/**
 * @brief Implements mep.org_literal_spans([rows]): the current buffer's literal (non-prose) spans.
 * @param L Lua state; optional arg 1 a set of 1-based rows to limit the answer to.
 * @return Number of values pushed (1: an array of {row=,col_start=,col_end=} tables).
 */
int l_org_literal_spans(lua_State *L) {
    const bool filtered = lua_istable(L, 1);
    const std::vector<OrgLiteralSpan> spans = GetEditor(L)->BufferLiteralSpans();
    lua_createtable(L, filtered ? 0 : static_cast<int>(spans.size()), 0);
    int out = 0;
    for (size_t i = 0; i < spans.size(); i++) {
        if (filtered) {
            lua_rawgeti(L, 1, spans[i].row);
            const bool wanted = lua_toboolean(L, -1) != 0;
            lua_pop(L, 1);
            if (!wanted) continue;
        }
        lua_createtable(L, 0, 3);
        lua_pushinteger(L, spans[i].row);
        lua_setfield(L, -2, "row");
        lua_pushinteger(L, spans[i].col_start);
        lua_setfield(L, -2, "col_start");
        lua_pushinteger(L, spans[i].col_end);
        lua_setfield(L, -2, "col_end");
        lua_rawseti(L, -2, ++out);
    }
    return 1;
}

// mep.org_latex_scan_fragments() -> {blocks = {{start_row=,end_row=,
// body=}, ...}, inlines = {{body=, parts={{row=,col_start=,col_end=},
// ...}}, ...}}: see OrgLatexScan (org_doc.h). An inline fragment carries
// one `parts` entry per row it touches -- nearly always exactly one, more
// only when the fragment crosses a line break -- rather than being one
// flat span, because all of its parts share a single render: the first
// part is where that render is drawn and the rest have to be concealed,
// which the caller can only get right if it knows they belong together.
/**
 * @brief Implements mep.org_latex_scan_fragments(): scans the buffer for LaTeX fragments (block and inline).
 * @param L Lua state.
 * @return Number of values pushed (1: a {blocks={{start_row=,end_row=,body=},...}, inlines={{body=,parts={{row=,col_start=,col_end=},...}},...}} table).
 */
namespace {
/** @brief Pushes a fragment scan as mep.org_latex_scan_fragments' {blocks=, inlines=} table. */
void PushOrgLatexFragments(lua_State *L, const OrgLatexFragments &result) {
    lua_createtable(L, 0, 2);
    lua_createtable(L, static_cast<int>(result.blocks.size()), 0);
    for (size_t i = 0; i < result.blocks.size(); i++) {
        const OrgLatexBlockFragment &b = result.blocks[i];
        lua_createtable(L, 0, 3);
        lua_pushinteger(L, b.start_row);
        lua_setfield(L, -2, "start_row");
        lua_pushinteger(L, b.end_row);
        lua_setfield(L, -2, "end_row");
        lua_pushlstring(L, b.body.data(), b.body.size());
        lua_setfield(L, -2, "body");
        lua_rawseti(L, -2, static_cast<int>(i + 1));
    }
    lua_setfield(L, -2, "blocks");
    lua_createtable(L, static_cast<int>(result.inlines.size()), 0);
    for (size_t i = 0; i < result.inlines.size(); i++) {
        const OrgLatexInlineFragment &s = result.inlines[i];
        lua_createtable(L, 0, 2);
        lua_pushlstring(L, s.body.data(), s.body.size());
        lua_setfield(L, -2, "body");
        lua_createtable(L, static_cast<int>(s.parts.size()), 0);
        for (size_t k = 0; k < s.parts.size(); k++) {
            const OrgLatexInlinePart &part = s.parts[k];
            lua_createtable(L, 0, 3);
            lua_pushinteger(L, part.row);
            lua_setfield(L, -2, "row");
            lua_pushinteger(L, part.col_start);
            lua_setfield(L, -2, "col_start");
            lua_pushinteger(L, part.col_end);
            lua_setfield(L, -2, "col_end");
            lua_rawseti(L, -2, static_cast<int>(k + 1));
        }
        lua_setfield(L, -2, "parts");
        lua_rawseti(L, -2, static_cast<int>(i + 1));
    }
    lua_setfield(L, -2, "inlines");
}
}  // namespace

int l_org_latex_scan_fragments(lua_State *L) {
    PushOrgLatexFragments(L, GetEditor(L)->OrgLatexScanFragments());
    return 1;
}

// mep.org_latex_scan_delta(cursor_row|nil, variant) -> the same shape as
// mep.org_latex_scan_fragments, less every inline fragment whose render is
// still registered where it is (Editor::OrgLatexScanDelta, which drops
// every span that is not). `variant` is the render's size and backend.
/**
 * @brief Implements mep.org_latex_scan_delta(cursor_row, variant): the fragment scan, keeping the inline renders that are still right.
 * @param L Lua state; arg 1 the 1-indexed row showing its source (nil for none), arg 2 the render variant string.
 * @return Number of values pushed (1: {blocks=, inlines=}).
 */
int l_org_latex_scan_delta(lua_State *L) {
    const int cursor_row = lua_isinteger(L, 1) ? static_cast<int>(lua_tointeger(L, 1)) - 1 : -1;
    const std::string variant = luaL_optstring(L, 2, "");
    PushOrgLatexFragments(L, GetEditor(L)->OrgLatexScanDelta(cursor_row, variant));
    return 1;
}

// Native reference-manager I/O. The manager owns the storage format and
// passes the snapshot it read so a stale edit cannot replace a newer one.
/**
 * @brief Implements mep.ref_data_dir(): returns mep's native user data directory.
 */
int l_ref_data_dir(lua_State *L) {
    const std::string dir = MepDataDir();
    lua_pushstring(L, dir.c_str());
    return 1;
}

/**
 * @brief Implements mep.ref_path(path): returns a canonical path and its filesystem kind.
 */
int l_ref_path(lua_State *L) {
    const char *path = luaL_checkstring(L, 1);
#if defined(__EMSCRIPTEN__)
    (void)path;
    lua_pushnil(L);
    return 1;
#else
    std::error_code ec;
    const auto absolute = std::filesystem::absolute(path, ec);
    if (ec) return 0;
    const auto resolved = std::filesystem::weakly_canonical(absolute, ec);
    if (ec) return 0;
    const auto status = std::filesystem::status(resolved, ec);
    const char *kind = "other";
    if (std::filesystem::is_regular_file(status)) kind = "file";
    if (std::filesystem::is_directory(status)) kind = "directory";
    if (status.type() == std::filesystem::file_type::not_found) kind = "missing";
    lua_pushstring(L, resolved.generic_string().c_str());
    lua_pushstring(L, kind);
    return 2;
#endif
}

/**
 * @brief Implements mep.ref_write(path, before, after): updates a reference file if the snapshot still matches.
 */
int l_ref_write(lua_State *L) {
    const char *path = luaL_checkstring(L, 1);
    size_t before_size = 0, after_size = 0;
    const char *before = luaL_checklstring(L, 2, &before_size);
    const char *after = luaL_checklstring(L, 3, &after_size);
    std::string error;
#if defined(__EMSCRIPTEN__)
    (void)path; (void)before; (void)after;
    error = "Reference libraries require a native filesystem";
#else
    Editor *ed = GetEditor(L);
    std::vector<int> open;
    for (int id = 0; id < ed->BufferCountForLua(); ++id) {
        if (!ed->BufferIsLive(id) || ed->GetTerminal(id)) continue;
        const Buffer &buffer = ed->GetBuffer(id);
        if (buffer.filename.empty()) continue;
        const std::string name = ed->ResolveBufferPath(buffer, buffer.filename);
        std::error_code ec;
        const auto absolute = std::filesystem::absolute(name, ec);
        if (ec) continue;
        const auto resolved = std::filesystem::weakly_canonical(absolute, ec);
        if (ec || resolved.generic_string() != path) continue;
        if (ed->BufferModifiedForLua(id)) {
            error = "Save the open buffer before updating " + std::string(path);
            break;
        }
        open.push_back(id);
    }
    if (error.empty()) {
        const std::string_view expected(before, before_size);
        if (mep::git::WriteFileAtomic(path, std::string_view(after, after_size), &error, &expected)) {
            for (int id : open) ed->ReloadBufferFromDisk(id, false);
        }
    }
#endif
    lua_pushboolean(L, error.empty());
    if (error.empty()) return 1;
    lua_pushstring(L, error.c_str());
    return 2;
}

#if !defined(__EMSCRIPTEN__)
Json ReadReferencePdfFields(const std::string &path) {
    Json fields = Json::Object();
    std::error_code ec;
    const auto size = std::filesystem::file_size(path, ec);
    constexpr size_t kMaxPdfBytes = 128 * 1024 * 1024;
    if (ec || size == 0 || size > kMaxPdfBytes) return fields;
    std::ifstream in(path, std::ios::binary);
    if (!in) return fields;
    std::vector<unsigned char> bytes(static_cast<size_t>(size));
    if (!in.read(reinterpret_cast<char *>(bytes.data()), static_cast<std::streamsize>(bytes.size()))) return fields;

    // The trailer and catalog are sufficient for metadata. Avoid loading
    // the page tree or rasterizing pages for a directory full of books.
    pdfxref::XrefTable xref;
    xref.Load(bytes.data(), bytes.size());
    if (xref.IsEncrypted() && !xref.Encryption()) return fields;
    const auto resolve = [&](const pdfobj::Object *value) {
        if (!value) return pdfobj::Object{};
        if (value->IsReference()) {
            return pdfxref::ResolveObject(bytes.data(), bytes.size(), xref, value->ref_val.num, value->ref_val.gen);
        }
        return *value;
    };
    const auto put = [&](const char *key, std::string value) {
        if (!value.empty() && value.size() <= 4096) fields[key] = std::move(value);
    };
    const auto info = resolve(xref.Trailer().Find("Info"));
    for (const auto &[key, field] : {std::pair{"Title", "title"}, {"Author", "author"},
                                       {"Publisher", "publisher"}, {"PublicationDate", "date"},
                                       {"DOI", "doi"}, {"ISBN", "isbn"}}) {
        const auto value = resolve(info.Find(key));
        if (value.IsString()) put(field, pdfobj::TextStringToUtf8(value.str_val));
    }

    const auto catalog = resolve(xref.Trailer().Find("Root"));
    const auto *metadata = catalog.Find("Metadata");
    if (!metadata || !metadata->IsReference()) return fields;
    pdfobj::Object dictionary;
    std::string raw, packet;
    constexpr size_t kMaxXmpBytes = 1024 * 1024;
    if (!pdfxref::ResolveStream(bytes.data(), bytes.size(), xref, metadata->ref_val.num, metadata->ref_val.gen,
                                &dictionary, &raw) ||
        raw.size() > kMaxXmpBytes || !pdffilter::DecodeStream(raw, &dictionary, &packet) || packet.size() > kMaxXmpBytes)
        return fields;
    xml::xml_document xmp;
    if (!xmp.load_buffer(packet.data(), packet.size())) return fields;
    const auto root = xmp.document_element();
    const auto rdf = std::string_view(root.name()) == "rdf:RDF" ? root : root.child("rdf:RDF");
    for (const auto &description : rdf.children("rdf:Description")) {
        for (const auto &[key, field] : {std::pair{"dc:title", "title"}, {"dc:creator", "author"},
                                           {"dc:publisher", "publisher"}, {"prism:publicationDate", "date"},
                                           {"prism:doi", "doi"}, {"prism:isbn", "isbn"},
                                           {"prism:publicationName", "journal"}, {"prism:volume", "volume"},
                                           {"prism:number", "number"}}) {
            const auto element = description.child(key);
            std::string value = element.text().get();
            if (value.empty()) value = description.attribute(key).as_string();
            if (value.empty()) {
                const auto container = element.first_child();
                for (const auto &item : container.children("rdf:li")) {
                    if (std::string_view(container.name()) == "rdf:Alt") {
                        if (value.empty() || std::string_view(item.attribute("xml:lang").as_string()) == "x-default")
                            value = item.text().get();
                    } else if (const std::string_view text = item.text().get(); !text.empty()) {
                        if (!value.empty()) value += field == std::string_view("author") ? " and " : "; ";
                        value += text;
                    }
                }
            }
            put(field, std::move(value));
        }
    }
    return fields;
}
#endif

/**
 * @brief Implements mep.ref_scan_pdfs(folder, known_files, done): scans for uncatalogued PDFs and reads metadata in the background.
 */
int l_ref_scan_pdfs(lua_State *L) {
    std::string folder = luaL_checkstring(L, 1);
    luaL_checktype(L, 2, LUA_TTABLE);
    luaL_checktype(L, 3, LUA_TFUNCTION);
#if defined(__EMSCRIPTEN__)
    return 0;
#else
    std::unordered_set<std::string> known;
    const auto count = static_cast<lua_Integer>(lua_rawlen(L, 2));
    for (lua_Integer i = 1; i <= count; ++i) {
        lua_rawgeti(L, 2, i);
        known.emplace(luaL_checkstring(L, -1));
        lua_pop(L, 1);
    }
    LuaEnv *env = GetLuaEnv(L);
    lua_pushvalue(L, 3);
    const int ref = luaL_ref(L, LUA_REGISTRYINDEX);
    auto results = std::make_shared<Json>(Json::Array());
    JobManager::Callbacks callbacks;
    callbacks.on_stdout = [results](const std::string &line) {
        Json row;
        if (Json::Parse(line, &row)) results->push_back(std::move(row));
    };
    callbacks.on_exit = [env, ref, results](int code) {
        env->CallRefWithJson(ref, code == 0 ? *results : Json());
        env->UnrefFunction(ref);
    };
    Job::Task task = [folder = std::move(folder), known = std::move(known)](
                         const Job::EmitLine &emit, const std::atomic<bool> &cancelled) {
        std::error_code ec;
        std::vector<std::string> paths;
        auto it = std::filesystem::recursive_directory_iterator(
            folder, std::filesystem::directory_options::skip_permission_denied, ec);
        for (; !ec && it != std::filesystem::recursive_directory_iterator{} && !cancelled.load(); it.increment(ec)) {
            std::error_code status_error;
            if (!it->is_regular_file(status_error) || it->is_symlink(status_error)) continue;
            std::string path = it->path().generic_string();
            if (IsPdfPath(path) && !known.count(path)) paths.push_back(std::move(path));
        }
        if (ec || cancelled.load()) return 1;
        std::sort(paths.begin(), paths.end());
        for (const auto &path : paths) {
            if (cancelled.load()) return 1;
            Json row = Json::Object();
            row["path"] = path;
            row["fields"] = ReadReferencePdfFields(path);
            emit(row.dump());
        }
        return 0;
    };
    lua_pushinteger(L, JobManager::Instance().SpawnTask(std::move(task), std::move(callbacks), "reference PDF import"));
    return 1;
#endif
}

/**
 * @brief Implements mep.ref_can_insert(): checks whether the current buffer accepts citation text.
 */
int l_ref_can_insert(lua_State *L) {
    lua_pushboolean(L, GetEditor(L)->CanInsertAtTextCursor());
    return 1;
}

/**
 * @brief Implements mep.can_insert_text(): checks whether the current buffer has an editable text cursor.
 */
int l_can_insert_text(lua_State *L) {
    lua_pushboolean(L, GetEditor(L)->CanInsertAtTextCursor());
    return 1;
}

/**
 * @brief Implements mep.ref_open_file(path): opens a file in a document pane on the right.
 */
int l_ref_open_file(lua_State *L) {
    const char *path = luaL_checkstring(L, 1);
    GetEditor(L)->OpenFileToRight(path, static_cast<int>(luaL_optinteger(L, 2, -1)));
    return 0;
}

/**
 * @brief Implements mep.picker_selected_data(): returns the highlighted picker item's data, or nil.
 */
int l_picker_selected_data(lua_State *L) {
    const Editor *ed = GetEditor(L);
    if (!ed->IsPickerOpen()) return 0;
    const auto &items = ed->PickerFilteredResults();
    const int index = ed->PickerSelected();
    if (index < 0 || static_cast<size_t>(index) >= items.size()) return 0;
    const std::string &data = items[static_cast<size_t>(index)].data;
    lua_pushlstring(L, data.data(), data.size());
    return 1;
}

/**
 * @brief Implements mep.mepml_citations(text): returns citation declarations and their line ranges in source order.
 */
int l_mepml_citations(lua_State *L) {
    size_t size = 0;
    const char *data = luaL_checklstring(L, 1, &size);
    std::istringstream input(std::string(data, size));
    std::vector<std::string> lines;
    std::string line;
    while (std::getline(input, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        lines.push_back(std::move(line));
    }
    const mepml::Document doc = mepml::Parse(lines, true);
    lua_newtable(L);
    int index = 1;
    for (const auto &block : doc.blocks) {
        if (block.kind != mepml::BlockKind::Citation || block.value.empty()) continue;
        lua_createtable(L, 0, 5);
        lua_pushlstring(L, block.value.data(), block.value.size());
        lua_setfield(L, -2, "key");
        lua_pushstring(L, block.keyword.c_str());
        lua_setfield(L, -2, "type");
        lua_pushinteger(L, block.line_start + 1);
        lua_setfield(L, -2, "first");
        lua_pushinteger(L, block.line_end + 1);
        lua_setfield(L, -2, "last");
        lua_createtable(L, 0, static_cast<int>(block.fields.size()));
        for (const auto &kv : block.fields) {
            lua_pushlstring(L, kv.second.data(), kv.second.size());
            lua_setfield(L, -2, kv.first.c_str());
        }
        lua_setfield(L, -2, "fields");
        lua_rawseti(L, -2, index++);
    }
    return 1;
}

// mep.org_bib_parse_files({text1, text2, ...}, first_crossref?) -> array of
// {type=, key=, file_index=, fields={name=value,...}} in source order.
/**
 * @brief Implements mep.org_bib_parse_files({text1, text2, ...}): parses BibTeX-style file contents into bibliography entries.
 * @param L Lua state; arg 1 is a Lua array of file-content strings.
 * @return Number of values pushed (1: the array of {type=,key=,fields={name=value,...}} tables).
 */
int l_org_bib_parse_files(lua_State *L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    std::vector<std::string> texts;
    lua_Integer n = static_cast<lua_Integer>(lua_rawlen(L, 1));
    for (lua_Integer i = 1; i <= n; i++) {
        lua_rawgeti(L, 1, i);
        texts.emplace_back(luaL_optstring(L, -1, ""));
        lua_pop(L, 1);
    }
    std::vector<Editor::OrgBibEntry> entries = GetEditor(L)->OrgBibParseFiles(texts, lua_toboolean(L, 2));
    lua_createtable(L, static_cast<int>(entries.size()), 0);
    for (size_t i = 0; i < entries.size(); i++) {
        const Editor::OrgBibEntry &e = entries[i];
        lua_createtable(L, 0, 4);
        lua_pushinteger(L, static_cast<lua_Integer>(e.file_index + 1));
        lua_setfield(L, -2, "file_index");
        lua_pushlstring(L, e.type.data(), e.type.size());
        lua_setfield(L, -2, "type");
        lua_pushlstring(L, e.key.data(), e.key.size());
        lua_setfield(L, -2, "key");
        lua_createtable(L, 0, static_cast<int>(e.fields.size()));
        for (const auto &kv : e.fields) {
            lua_pushlstring(L, kv.second.data(), kv.second.size());
            lua_setfield(L, -2, kv.first.c_str());
        }
        lua_setfield(L, -2, "fields");
        lua_rawseti(L, -2, static_cast<int>(i + 1));
    }
    return 1;
}

// mep_org_bib_cite_at_cursor() -> array of citation keys under the
// cursor, or an empty table if none: see Editor::OrgBibCiteAtCursor.
// Bare global, same reason as the Org-0/mep_lsp_*/mep_org_resolve_path
// primitives.
/**
 * @brief Implements the bare global mep_org_bib_cite_at_cursor(): finds citation keys at the cursor.
 * @param L Lua state.
 * @return Number of values pushed (1: the array of citation keys under the cursor, empty if none).
 */
int l_org_bib_cite_at_cursor_global(lua_State *L) {
    std::vector<std::string> keys = GetEditor(L)->OrgBibCiteAtCursor();
    lua_createtable(L, static_cast<int>(keys.size()), 0);
    for (size_t i = 0; i < keys.size(); i++) {
        lua_pushlstring(L, keys[i].data(), keys[i].size());
        lua_rawseti(L, -2, static_cast<int>(i + 1));
    }
    return 1;
}

namespace {
// Helpers shared by the OrgRoam bindings below: read a Lua array of
// strings (arg index `idx`) into a std::vector<std::string>, or push
// one back.
/**
 * @brief Reads a Lua array of strings at the given stack index into a std::vector<std::string>.
 * @param L Lua state to read from.
 * @param idx Stack index of the Lua array table.
 * @return The array's elements as strings (missing/non-string elements read as "").
 */
std::vector<std::string> ReadStringArray(lua_State *L, int idx) {
    std::vector<std::string> out;
    lua_Integer n = static_cast<lua_Integer>(lua_rawlen(L, idx));
    for (lua_Integer i = 1; i <= n; i++) {
        lua_rawgeti(L, idx, i);
        out.emplace_back(luaL_optstring(L, -1, ""));
        lua_pop(L, 1);
    }
    return out;
}

/**
 * @brief Pushes a std::vector<std::string> onto the Lua stack as a 1-indexed array table of strings.
 * @param L Lua state to push onto.
 * @param items Strings to push.
 */
void PushStringArray(lua_State *L, const std::vector<std::string> &items) {
    lua_createtable(L, static_cast<int>(items.size()), 0);
    for (size_t i = 0; i < items.size(); i++) {
        lua_pushlstring(L, items[i].data(), items[i].size());
        lua_rawseti(L, -2, static_cast<int>(i + 1));
    }
}
}  // namespace

// mep.org_roam_files_in({dir1, dir2, ...}) -> array of paths: see
// Editor::OrgRoamFilesIn.
/**
 * @brief Implements mep.org_roam_files_in({dir1, dir2, ...}): lists org-roam note files under the given directories.
 * @param L Lua state; arg 1 is a Lua array of directory paths.
 * @return Number of values pushed (1: the array of file paths).
 */
int l_org_roam_files_in(lua_State *L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    std::vector<std::string> dirs = ReadStringArray(L, 1);
    PushStringArray(L, GetEditor(L)->OrgRoamFilesIn(dirs));
    return 1;
}

// mep.org_roam_title_of({line1, line2, ...}) -> title string or nil:
// see Editor::OrgRoamTitleOf.
/**
 * @brief Implements mep.org_roam_title_of({line1, line2, ...}): extracts an org-roam note's title from its file lines.
 * @param L Lua state; arg 1 is a Lua array of the file's lines.
 * @return Number of values pushed (1: the title string, or nil if none was found).
 */
int l_org_roam_title_of(lua_State *L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    std::vector<std::string> lines = ReadStringArray(L, 1);
    std::vector<std::string> kws = ReadOrgTodoKeywords(L);
    std::pair<bool, std::string> result = GetEditor(L)->OrgRoamTitleOf(lines, kws);
    if (!result.first) {
        lua_pushnil(L);
    } else {
        lua_pushlstring(L, result.second.data(), result.second.size());
    }
    return 1;
}

// mep.org_roam_ensure_id() -> id string: see Editor::OrgRoamEnsureId.
/**
 * @brief Implements mep.org_roam_ensure_id(): ensures the current org-roam note has an :ID:, generating one if missing.
 * @param L Lua state.
 * @return Number of values pushed (1: the note's ID string).
 */
int l_org_roam_ensure_id(lua_State *L) {
    std::string id = GetEditor(L)->OrgRoamEnsureId();
    lua_pushlstring(L, id.data(), id.size());
    return 1;
}

// mep.org_roam_find_backlink_lines({line1, ...}, target_id) -> array of
// 1-indexed line numbers: see Editor::OrgRoamFindBacklinkLines.
/**
 * @brief Implements mep.org_roam_find_backlink_lines({line1, ...}, target_id): finds lines linking to a given org-roam ID.
 * @param L Lua state; arg 1 is a Lua array of the file's lines, arg 2 is the target note's ID.
 * @return Number of values pushed (1: the array of 1-indexed line numbers containing a link to target_id).
 */
int l_org_roam_find_backlink_lines(lua_State *L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    std::vector<std::string> lines = ReadStringArray(L, 1);
    const char *target_id = luaL_checkstring(L, 2);
    std::vector<int> result = GetEditor(L)->OrgRoamFindBacklinkLines(lines, target_id);
    lua_createtable(L, static_cast<int>(result.size()), 0);
    for (size_t i = 0; i < result.size(); i++) {
        lua_pushinteger(L, result[i]);
        lua_rawseti(L, -2, static_cast<int>(i + 1));
    }
    return 1;
}

// mep.org_roam_parse_file_index({line1, ...}) -> {has_id=,id=,title=,
// links={...}} or {has_id=false} if the file has no :ID:: see
// Editor::OrgRoamParseFileIndex.
/**
 * @brief Implements mep.org_roam_parse_file_index({line1, ...}): extracts an org-roam file's ID, title, and outgoing links for index-building.
 * @param L Lua state; arg 1 is a Lua array of the file's lines.
 * @return Number of values pushed (1: a {has_id=,id=,title=,links={...}} table, or {has_id=false} if the file has no :ID:).
 */
int l_org_roam_parse_file_index(lua_State *L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    std::vector<std::string> lines = ReadStringArray(L, 1);
    std::vector<std::string> kws = ReadOrgTodoKeywords(L);
    Editor::OrgRoamFileIndexEntry entry = GetEditor(L)->OrgRoamParseFileIndex(lines, kws);
    lua_createtable(L, 0, 4);
    lua_pushboolean(L, entry.has_id);
    lua_setfield(L, -2, "has_id");
    if (entry.has_id) {
        lua_pushlstring(L, entry.id.data(), entry.id.size());
        lua_setfield(L, -2, "id");
        if (entry.has_title) {
            lua_pushlstring(L, entry.title.data(), entry.title.size());
        } else {
            lua_pushnil(L);
        }
        lua_setfield(L, -2, "title");
        PushStringArray(L, entry.links);
        lua_setfield(L, -2, "links");
    }
    return 1;
}

// mep.org_roam_slugify(title) -> slug string: see OrgRoamSlugify.
/**
 * @brief Implements mep.org_roam_slugify(title): converts a note title into a filesystem-safe slug.
 * @param L Lua state; arg 1 is the title string.
 * @return Number of values pushed (1: the slugified string).
 */
int l_org_roam_slugify(lua_State *L) {
    const char *title = luaL_checkstring(L, 1);
    std::string slug = OrgRoamSlugify(title);
    lua_pushlstring(L, slug.data(), slug.size());
    return 1;
}

// mep.org_table_align(): see Editor::OrgTableAlign.
/**
 * @brief Implements mep.org_table_align(): reformats the org table under the cursor to align its columns.
 * @param L Lua state.
 * @return Number of values pushed (0).
 */
int l_org_table_align(lua_State *L) {
    GetEditor(L)->OrgTableAlign();
    return 0;
}

// mep.org_link_at_cursor() -> target, desc (desc nil if none), or nil:
// see Editor::OrgLinkAtCursor.
/**
 * @brief Implements mep.org_link_at_cursor(): reads the org link under the cursor, if any.
 * @param L Lua state.
 * @return Number of values pushed (1 or 2: the link target and, if present, its description; or 1 nil if no link is under the cursor).
 */
int l_org_link_at_cursor(lua_State *L) {
    Editor::OrgLinkAtCursorResult r = GetEditor(L)->OrgLinkAtCursor();
    if (!r.found) {
        lua_pushnil(L);
        return 1;
    }
    lua_pushlstring(L, r.target.data(), r.target.size());
    if (r.has_desc) {
        lua_pushlstring(L, r.desc.data(), r.desc.size());
    } else {
        lua_pushnil(L);
    }
    return 2;
}

// mep.org_timestamp_insert(active): see Editor::OrgTimestampInsert.
/**
 * @brief Implements mep.org_timestamp_insert(active): inserts an org timestamp at the cursor.
 * @param L Lua state; arg 1 is a boolean, true for an active (<...>) timestamp, false for inactive ([...]).
 * @return Number of values pushed (0).
 */
int l_org_timestamp_insert(lua_State *L) {
    bool active = lua_toboolean(L, 1);
    GetEditor(L)->OrgTimestampInsert(active);
    return 0;
}

// mep.org_timestamp_shift(delta_days): see Editor::OrgTimestampShift.
/**
 * @brief Implements mep.org_timestamp_shift(delta_days): shifts the org timestamp under/near the cursor by a number of days.
 * @param L Lua state; arg 1 is the number of days to shift by (may be negative).
 * @return Number of values pushed (0).
 */
int l_org_timestamp_shift(lua_State *L) {
    int delta_days = static_cast<int>(luaL_checkinteger(L, 1));
    GetEditor(L)->OrgTimestampShift(delta_days);
    return 0;
}

// mep.org_timestamp_at(line, col) -> {col_start=,col_end=,body=,
// active=} or nil: see Editor::OrgTimestampAt. Exposed so the still-Lua
// mep.org_timestamp_set_repeater can keep calling it.
/**
 * @brief Implements mep.org_timestamp_at(line, col): finds an org timestamp overlapping a given column in a line.
 * @param L Lua state; arg 1 is the line text, arg 2 is the column to check.
 * @return Number of values pushed (1: a {col_start=,col_end=,body=,active=} table, or nil if no timestamp is at that column).
 */
int l_org_timestamp_at(lua_State *L) {
    const char *line = luaL_checkstring(L, 1);
    int col = static_cast<int>(luaL_checkinteger(L, 2));
    Editor::OrgTimestampMatch m = GetEditor(L)->OrgTimestampAt(line, col);
    if (!m.found) {
        lua_pushnil(L);
        return 1;
    }
    lua_createtable(L, 0, 4);
    lua_pushinteger(L, m.col_start);
    lua_setfield(L, -2, "col_start");
    lua_pushinteger(L, m.col_end);
    lua_setfield(L, -2, "col_end");
    lua_pushlstring(L, m.body.data(), m.body.size());
    lua_setfield(L, -2, "body");
    lua_pushboolean(L, m.active);
    lua_setfield(L, -2, "active");
    return 1;
}

// mep.org_footnote_jump(): see Editor::OrgFootnoteJump.
/**
 * @brief Implements mep.org_footnote_jump(): jumps between an org footnote reference and its definition.
 * @param L Lua state.
 * @return Number of values pushed (0).
 */
int l_org_footnote_jump(lua_State *L) {
    GetEditor(L)->OrgFootnoteJump();
    return 0;
}

// mep.org_set_planning(kind): see Editor::OrgSetPlanning.
/**
 * @brief Implements mep.org_set_planning(kind): sets/updates a SCHEDULED or DEADLINE planning line on the current headline.
 * @param L Lua state; arg 1 is the planning kind ("SCHEDULED" or "DEADLINE").
 * @return Number of values pushed (0).
 */
int l_org_set_planning(lua_State *L) {
    const char *kind = luaL_checkstring(L, 1);
    std::vector<std::string> kws = ReadOrgTodoKeywords(L);
    GetEditor(L)->OrgSetPlanning(kind, kws);
    return 0;
}

// mep.org_export_heading(format, level, title) -> heading string: see
// OrgExportHeading.
/**
 * @brief Implements mep.org_export_heading(format, level, title): formats a heading string for the given export format.
 * @param L Lua state; arg 1 is the export format name, arg 2 is the heading level, arg 3 is the heading title text.
 * @return Number of values pushed (1: the formatted heading string).
 */
int l_org_export_heading(lua_State *L) {
    const char *format = luaL_checkstring(L, 1);
    int level = static_cast<int>(luaL_checkinteger(L, 2));
    const char *title = luaL_checkstring(L, 3);
    std::string result = OrgExportHeading(format, level, title);
    lua_pushlstring(L, result.data(), result.size());
    return 1;
}

// mep.org_html_escape(s) -> escaped string: see OrgHtmlEscape.
/**
 * @brief Implements mep.org_html_escape(s): HTML-escapes a string for org HTML export.
 * @param L Lua state; arg 1 is the string to escape.
 * @return Number of values pushed (1: the escaped string).
 */
int l_org_html_escape(lua_State *L) {
    const char *s = luaL_checkstring(L, 1);
    std::string result = OrgHtmlEscape(s);
    lua_pushlstring(L, result.data(), result.size());
    return 1;
}

// mep.org_subtree_end_lines({line1, ...}, row) -> row: see
// OrgSubtreeEndLines.
/**
 * @brief Implements mep.org_subtree_end_lines({line1, ...}, row): finds the last row of the subtree rooted at row, given a plain line array instead of a buffer.
 * @param L Lua state; arg 1 is a Lua array of the buffer's lines, arg 2 is the headline row.
 * @return Number of values pushed (1: the subtree's last row number).
 */
int l_org_subtree_end_lines(lua_State *L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    std::vector<std::string> lines = ReadStringArray(L, 1);
    int row = static_cast<int>(luaL_checkinteger(L, 2));
    std::vector<std::string> kws = ReadOrgTodoKeywords(L);
    lua_pushinteger(L, OrgSubtreeEndLines(lines, row, kws));
    return 1;
}

// mep.org_collect_macros({line1, ...}) -> {name = body, ...}: see
// OrgCollectMacros.
/**
 * @brief Implements mep.org_collect_macros({line1, ...}): collects #+MACRO: definitions from a set of lines.
 * @param L Lua state; arg 1 is a Lua array of lines to scan.
 * @return Number of values pushed (1: a {name = body, ...} table of macro definitions).
 */
int l_org_collect_macros(lua_State *L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    std::vector<std::string> lines = ReadStringArray(L, 1);
    std::map<std::string, std::string> macros = OrgCollectMacros(lines);
    lua_createtable(L, 0, static_cast<int>(macros.size()));
    for (const auto &kv : macros) {
        lua_pushlstring(L, kv.second.data(), kv.second.size());
        lua_setfield(L, -2, kv.first.c_str());
    }
    return 1;
}

// mep.org_expand_macro_line(line, macros) -> expanded string: see
// OrgExpandMacroLine.
/**
 * @brief Implements mep.org_expand_macro_line(line, macros): expands {{{macro(...)}}} references in a line using a table of macro definitions.
 * @param L Lua state; arg 1 is the line text, arg 2 is a Lua table mapping macro names to their bodies.
 * @return Number of values pushed (1: the expanded line).
 */
int l_org_expand_macro_line(lua_State *L) {
    const char *line = luaL_checkstring(L, 1);
    luaL_checktype(L, 2, LUA_TTABLE);
    std::map<std::string, std::string> macros;
    lua_pushnil(L);
    while (lua_next(L, 2) != 0) {
        if (lua_type(L, -2) == LUA_TSTRING && lua_type(L, -1) == LUA_TSTRING) {
            macros[lua_tostring(L, -2)] = lua_tostring(L, -1);
        }
        lua_pop(L, 1);
    }
    std::string result = OrgExpandMacroLine(line, macros);
    lua_pushlstring(L, result.data(), result.size());
    return 1;
}

// mep_org_babel_should_wrap_main(lang_key, args_str) -> bool: see
// OrgBabelShouldWrapMain. Bare global (not a mep.* field) -- kBuiltinOrgBabel
// and kBuiltinOrgPolyglot (two separate DoString chunks) both call this
// by its bare-global name, same reason as mep_org_src_block_at.
/**
 * @brief Implements the bare global mep_org_babel_should_wrap_main(lang_key, args_str): decides whether a babel source block needs a "main" wrapper for the given language and header args.
 * @param L Lua state; arg 1 is the language key, arg 2 is the block's header args string.
 * @return Number of values pushed (1: boolean, whether wrapping is needed).
 */
int l_org_babel_should_wrap_main_global(lua_State *L) {
    const char *lang_key = luaL_checkstring(L, 1);
    const char *args_str = luaL_checkstring(L, 2);
    lua_pushboolean(L, OrgBabelShouldWrapMain(lang_key, args_str));
    return 1;
}

// mep.org_babel_format_literal(raw) -> formatted literal string: see
// OrgBabelFormatLiteral. `raw` is coerced to a string on the Lua side
// first (luaL_checkstring already stringifies a number arg the same
// way `tostring(raw)` did).
/**
 * @brief Implements mep.org_babel_format_literal(raw): formats a raw babel result value as a literal-example string.
 * @param L Lua state; arg 1 is the raw value (coerced to a string by luaL_checkstring).
 * @return Number of values pushed (1: the formatted literal string).
 */
int l_org_babel_format_literal(lua_State *L) {
    const char *raw = luaL_checkstring(L, 1);
    std::string result = OrgBabelFormatLiteral(raw);
    lua_pushlstring(L, result.data(), result.size());
    return 1;
}

// mep.org_parse_vars(args_str) -> {name = value, ...}: see OrgParseVars.
/**
 * @brief Implements mep.org_parse_vars(args_str): parses a babel header args string's :var entries.
 * @param L Lua state; arg 1 is the header args string.
 * @return Number of values pushed (1: a {name = value, ...} table of parsed variables).
 */
int l_org_parse_vars(lua_State *L) {
    const char *args_str = luaL_checkstring(L, 1);
    std::map<std::string, std::string> vars = OrgParseVars(args_str);
    lua_createtable(L, 0, static_cast<int>(vars.size()));
    for (const auto &kv : vars) {
        lua_pushlstring(L, kv.second.data(), kv.second.size());
        lua_setfield(L, -2, kv.first.c_str());
    }
    return 1;
}

// mep.org_parse_results(args_str) -> {[mode] = true, ...}: see
// OrgParseResults.
/**
 * @brief Implements mep.org_parse_results(args_str): parses a babel header args string's :results modes.
 * @param L Lua state; arg 1 is the header args string.
 * @return Number of values pushed (1: a {[mode] = true, ...} set-table of the requested results modes).
 */
int l_org_parse_results(lua_State *L) {
    const char *args_str = luaL_checkstring(L, 1);
    std::set<std::string> modes = OrgParseResults(args_str);
    lua_createtable(L, 0, static_cast<int>(modes.size()));
    for (const std::string &m : modes) {
        lua_pushboolean(L, true);
        lua_setfield(L, -2, m.c_str());
    }
    return 1;
}

// mep.org_header_arg(args_str, key) -> value string: see
// OrgHeaderArgValue. The reader the babel pipeline uses everywhere it
// used to pattern-match `':KEY%s+(%S+)'` in Lua, which only ever saw a
// value's first word.
/**
 * @brief Implements mep.org_header_arg(args_str, key): reads one header argument's whole value.
 * @param L Lua state; arg 1 is the header-args text, arg 2 the key without its colon.
 * @return Number of values pushed (1: the value, or nil when the key is not written).
 */
int l_org_header_arg(lua_State *L) {
    const char *args = luaL_checkstring(L, 1);
    const char *key = luaL_checkstring(L, 2);
    if (!OrgHeaderArgPresent(args, key)) {
        lua_pushnil(L);
        return 1;
    }
    const std::string value = OrgHeaderArgValue(args, key);
    lua_pushlstring(L, value.data(), value.size());
    return 1;
}

// mep.org_shell_expand(value, cwd?) -> expanded value: runs the `$(...)`
// / backtick command substitutions and `$VAR` references in one header
// argument's value (OrgExpandShellSubstitutions) and hands back the
// result. What makes `:flags $(pkg-config --cflags foo)` reach the
// compiler as real include flags -- babel spawns argv directly, with no
// shell anywhere in the chain to do this for it.
//
// Each command runs synchronously under `/bin/sh -c` in `cwd` (the
// block's own run directory, so a substitution can name a relative path
// the block itself would), because the value is needed to *build* the
// argv that mep.job_start is then given -- there is nothing to defer it
// into. They are expected to be small (`pkg-config`, `uname`,
// `llvm-config`); a command that blocks blocks the UI thread, same as any
// other synchronous call from Lua.
namespace {
/**
 * @brief Runs one command under `/bin/sh -c` in a directory and captures its standard output.
 * @param command The command text, as written between the substitution's delimiters.
 * @param cwd The directory to run it in; empty means mep's own current directory.
 * @return The command's standard output; "" when the shell could not be started at all.
 */
std::string RunShellCapture(const std::string &command, const std::string &cwd) {
#if defined(__EMSCRIPTEN__)
    (void)command;
    (void)cwd;
    return std::string();
#else
    // `cd` in the same shell rather than chdir() here: mep's own working
    // directory is shared with every other thread, and the substitution
    // must not move it. A single-quoted path with `'` escaped the POSIX
    // way ('\'') so a directory name may contain anything at all.
    std::string script;
    if (!cwd.empty()) {
        std::string quoted = "'";
        for (const char c : cwd) {
            if (c == '\'') {
                quoted += "'\\''";
            } else {
                quoted += c;
            }
        }
        quoted += "'";
        script = "cd " + quoted + " && ";
    }
    script += command;
    // NOLINTBEGIN(cert-env33-c) -- running the document's own command is
    // the entire point here; the block it came from is about to be
    // compiled and executed anyway.
    FILE *pipe = popen(script.c_str(), "r");
    // NOLINTEND(cert-env33-c)
    if (pipe == nullptr) return std::string();
    std::string out;
    std::array<char, 1024> buf{};
    while (std::fgets(buf.data(), static_cast<int>(buf.size()), pipe) != nullptr) out += buf.data();
    pclose(pipe);
    return out;
#endif
}
}  // namespace

/**
 * @brief Implements mep.org_shell_expand(value, cwd?): expands command substitutions and $VARs in a header-arg value.
 * @param L Lua state; arg 1 is the value, optional arg 2 the directory the commands run in.
 * @return Number of values pushed (1: the expanded value).
 */
int l_org_shell_expand(lua_State *L) {
    const std::string value = luaL_checkstring(L, 1);
    if (!OrgValueNeedsShellExpansion(value)) {
        lua_pushlstring(L, value.data(), value.size());
        return 1;
    }
    const std::string cwd = lua_isstring(L, 2) ? lua_tostring(L, 2) : "";
    const std::string expanded = OrgExpandShellSubstitutions(
        value, [&cwd](const std::string &command) { return RunShellCapture(command, cwd); });
    lua_pushlstring(L, expanded.data(), expanded.size());
    return 1;
}

// mep.org_merge_header_args({args1, args2, ...}) -> merged args string:
// see OrgMergeHeaderArgs.
/**
 * @brief Implements mep.org_merge_header_args({args, ...}): merges header-arg layers in precedence order.
 * @param L Lua state; arg 1 is an array of arguments strings, least significant first.
 * @return Number of values pushed (1: the merged arguments string).
 */
int l_org_merge_header_args(lua_State *L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    const std::string merged = OrgMergeHeaderArgs(ReadStringArray(L, 1));
    lua_pushlstring(L, merged.data(), merged.size());
    return 1;
}

namespace {
/**
 * @brief Reads an OrgResultsOptions out of a Lua table plus the block's args string.
 * @param L Lua state.
 * @param args_idx Stack index of the header-args string.
 * @param lang_idx Stack index of the block's language tag.
 * @param file_link_idx Stack index of the "already an org link" boolean.
 * @return The options.
 */
OrgResultsOptions ReadResultsOptions(lua_State *L, int args_idx, int lang_idx, int file_link_idx) {
    OrgResultsOptions opts = OrgResultsOptionsFrom(luaL_checkstring(L, args_idx), luaL_optstring(L, lang_idx, ""));
    opts.file_link = lua_toboolean(L, file_link_idx) != 0;
    return opts;
}
}  // namespace

// mep.org_format_results({line, ...}, args_str, lang, file_link) ->
// {line, ...}, raw: see OrgFormatResultsBody/OrgResultsBodyIsRaw. `raw`
// tells the caller the lines are already org markup and must be spliced
// in untouched.
/**
 * @brief Implements mep.org_format_results(lines, args_str, lang, file_link): shapes a run's output into results lines.
 * @param L Lua state; arg 1 is the output lines, arg 2 the header args, arg 3 the language, arg 4 whether the output is already an org link.
 * @return Number of values pushed (2: the results lines, and whether they are raw org markup).
 */
int l_org_format_results(lua_State *L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    const std::vector<std::string> out_lines = ReadStringArray(L, 1);
    const OrgResultsOptions opts = ReadResultsOptions(L, 2, 3, 4);
    PushStringArray(L, OrgFormatResultsBody(out_lines, opts));
    lua_pushboolean(L, OrgResultsBodyIsRaw(opts) ? 1 : 0);
    return 2;
}

// mep.org_results_is_raw(args_str, lang) -> bool: whether a block with
// those header args writes its results as unquoted org markup (`:results
// raw`/`org`/`verbatim`, a `:wrap`, a table/list/file). The same answer
// mep.org_format_results returns second, for the callers that have to
// know before they have any output to format -- finding the results
// already written needs it, since an unquoted body carries no marker.
/**
 * @brief Implements mep.org_results_is_raw(args_str, lang): reports whether a block's results body is unquoted org markup.
 * @param L Lua state; arg 1 is the header-args text, arg 2 the language.
 * @return Number of values pushed (1: the boolean).
 */
int l_org_results_is_raw(lua_State *L) {
    lua_pushboolean(L, OrgResultsBodyIsRaw(OrgResultsOptionsFrom(luaL_checkstring(L, 1), luaL_optstring(L, 2, ""))) ? 1
                                                                                                                   : 0);
    return 1;
}

// mep.org_results_handling(args_str) -> "replace"|"append"|"prepend"|
// "none"|"silent": the `:results` word that decides what happens to the
// results already under the block. "" (unwritten) reports as "replace",
// which is org's default.
/**
 * @brief Implements mep.org_results_handling(args_str): reads the `:results` handling facet.
 * @param L Lua state; arg 1 is the header-args text.
 * @return Number of values pushed (1: the handling word, defaulted to "replace").
 */
int l_org_results_handling(lua_State *L) {
    const std::string results = OrgHeaderArgValue(luaL_checkstring(L, 1), "results");
    std::string handling = OrgResultsFacetValue(results, "handling");
    if (handling.empty()) handling = "replace";
    lua_pushlstring(L, handling.data(), handling.size());
    return 1;
}

// mep.org_noweb_expand({line, ...}, {name = body, ...}, sep, depth) ->
// {line, ...}: see OrgNowebExpand.
/**
 * @brief Implements mep.org_noweb_expand(body, blocks, sep, depth): expands `<<name>>` references in a block body.
 * @param L Lua state; arg 1 is the body lines, arg 2 a name->body table, arg 3 the `:noweb-sep` value, arg 4 the recursion limit.
 * @return Number of values pushed (1: the expanded body lines).
 */
int l_org_noweb_expand(lua_State *L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    luaL_checktype(L, 2, LUA_TTABLE);
    const std::vector<std::string> body = ReadStringArray(L, 1);
    std::map<std::string, std::string> blocks;
    lua_pushnil(L);
    while (lua_next(L, 2) != 0) {
        if (lua_type(L, -2) == LUA_TSTRING && lua_type(L, -1) == LUA_TSTRING) {
            blocks[lua_tostring(L, -2)] = lua_tostring(L, -1);
        }
        lua_pop(L, 1);
    }
    const char *sep = luaL_optstring(L, 3, "");
    const int depth = static_cast<int>(luaL_optinteger(L, 4, 8));
    PushStringArray(L, OrgNowebExpand(body, blocks, sep, depth));
    return 1;
}

// mep.org_noweb_expands_in(noweb_value, context) -> bool: see
// OrgNowebExpandsIn.
/**
 * @brief Implements mep.org_noweb_expands_in(noweb, context): reports whether `:noweb` asks for expansion here.
 * @param L Lua state; arg 1 is the `:noweb` value, arg 2 the context ("eval", "tangle", "export").
 * @return Number of values pushed (1: the boolean).
 */
int l_org_noweb_expands_in(lua_State *L) {
    lua_pushboolean(L, OrgNowebExpandsIn(luaL_optstring(L, 1, ""), luaL_checkstring(L, 2)) ? 1 : 0);
    return 1;
}

// mep.org_apply_block_switches({line, ...}, begin_line, counter) ->
// {line, ...}, next_counter: see OrgParseBlockSwitches/
// OrgApplyBlockSwitches. Returns the body unchanged (and the counter
// untouched) for a line carrying no switches, so a caller can apply it
// unconditionally.
/**
 * @brief Implements mep.org_apply_block_switches(body, begin_line, counter): applies `-n`/`+n`/`-r`/`-k` to a block body.
 * @param L Lua state; arg 1 is the body lines, arg 2 the `#+begin_` line, arg 3 the running `+n` counter.
 * @return Number of values pushed (2: the displayed body lines, and the advanced counter).
 */
int l_org_apply_block_switches(lua_State *L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    const std::vector<std::string> body = ReadStringArray(L, 1);
    const OrgBlockSwitches sw = OrgParseBlockSwitches(luaL_checkstring(L, 2));
    int counter = static_cast<int>(luaL_optinteger(L, 3, 1));
    PushStringArray(L, OrgApplyBlockSwitches(body, sw, &counter));
    lua_pushinteger(L, counter);
    return 2;
}

// mep.org_tangle_options(args_str) -> {shebang=, mode=, mkdirp=,
// padline=, comments=}: see OrgTangleOptionsFrom.
/**
 * @brief Implements mep.org_tangle_options(args_str): reads a block's tangle-side header arguments.
 * @param L Lua state; arg 1 is the header-args text.
 * @return Number of values pushed (1: the options table).
 */
int l_org_tangle_options(lua_State *L) {
    const OrgTangleOptions opts = OrgTangleOptionsFrom(luaL_checkstring(L, 1));
    lua_createtable(L, 0, 5);
    lua_pushlstring(L, opts.shebang.data(), opts.shebang.size());
    lua_setfield(L, -2, "shebang");
    lua_pushinteger(L, OrgParseTangleMode(opts.mode));
    lua_setfield(L, -2, "mode");
    lua_pushboolean(L, opts.mkdirp ? 1 : 0);
    lua_setfield(L, -2, "mkdirp");
    lua_pushboolean(L, opts.padline ? 1 : 0);
    lua_setfield(L, -2, "padline");
    lua_pushlstring(L, opts.comments.data(), opts.comments.size());
    lua_setfield(L, -2, "comments");
    return 1;
}

// mep.org_tangle_comment(comments, prefix, org_file, name, row, opening)
// -> {line, ...}: see OrgTangleComment.
/**
 * @brief Implements mep.org_tangle_comment(...): renders the comment lines that bracket one tangled block.
 * @param L Lua state; args are the `:comments` value, the language's comment prefix, the org file, the block name, its row and whether this opens the block.
 * @return Number of values pushed (1: the comment lines, empty when `:comments` asks for none).
 */
int l_org_tangle_comment(lua_State *L) {
    PushStringArray(L, OrgTangleComment(luaL_optstring(L, 1, ""), luaL_optstring(L, 2, "# "),
                                        luaL_optstring(L, 3, ""), luaL_optstring(L, 4, ""),
                                        static_cast<int>(luaL_optinteger(L, 5, 0)), lua_toboolean(L, 6) != 0));
    return 1;
}

// mep.org_exports(exports_value) -> code_bool, results_bool: see
// OrgExportsCode/OrgExportsResults.
/**
 * @brief Implements mep.org_exports(value): reports what an export includes for a block.
 * @param L Lua state; arg 1 is the `:exports` value.
 * @return Number of values pushed (2: whether the code is included, and whether the results are).
 */
int l_org_exports(lua_State *L) {
    const char *value = luaL_optstring(L, 1, "");
    lua_pushboolean(L, OrgExportsCode(value) ? 1 : 0);
    lua_pushboolean(L, OrgExportsResults(value) ? 1 : 0);
    return 2;
}

// mep.org_splice_results({line, ...}, after_row, {block line, ...},
// handling[, raw_body]) -> {line, ...}: see OrgSpliceResultsBlock. One
// writer for both the live buffer and the export-time scratch copy, so
// `:wrap`, `:results drawer` and the rest are recognized as an existing
// results block by both rather than only by whichever grew its own
// matcher. `raw_body` says the block writes an unquoted body (the
// mep.org_format_results second return), which has no per-line marker
// to recognize it by.
/**
 * @brief Implements mep.org_splice_results(lines, after_row, block, handling, raw_body): writes a results block into a document copy.
 * @param L Lua state; arg 1 is the document lines, arg 2 the `#+end_src` row, arg 3 the results block, arg 4 the `:results` handling word, arg 5 whether the body is unquoted org markup.
 * @return Number of values pushed (1: the document with the results written).
 */
int l_org_splice_results(lua_State *L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    luaL_checktype(L, 3, LUA_TTABLE);
    const std::vector<std::string> lines = ReadStringArray(L, 1);
    const int after_row = static_cast<int>(luaL_checkinteger(L, 2));
    const std::vector<std::string> block = ReadStringArray(L, 3);
    PushStringArray(L, OrgSpliceResultsBlock(lines, after_row, block, luaL_optstring(L, 4, "replace"),
                                             lua_toboolean(L, 5) != 0));
    return 1;
}

// mep.org_find_results({line, ...}, after_row[, raw_body]) -> start_row,
// end_row (or nil): see OrgFindResultsBlock.
/**
 * @brief Implements mep.org_find_results(lines, after_row, raw_body): locates the results block under a src block.
 * @param L Lua state; arg 1 is the document lines, arg 2 the `#+end_src` row, arg 3 whether the body is unquoted org markup.
 * @return Number of values pushed (2 rows, or 1 nil when no results block follows).
 */
int l_org_find_results(lua_State *L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    const std::vector<std::string> lines = ReadStringArray(L, 1);
    int start = 0, end = 0;
    if (!OrgFindResultsBlock(lines, static_cast<int>(luaL_checkinteger(L, 2)), &start, &end,
                             lua_toboolean(L, 3) != 0)) {
        lua_pushnil(L);
        return 1;
    }
    lua_pushinteger(L, start);
    lua_pushinteger(L, end);
    return 2;
}

// mep.org_apply_export_gates({line, ...}) -> {line, ...}: see
// OrgApplyExportGates. Applied by every export backend, on both the
// interactive path and the one-shot `mep --export-org` one -- `:exports`
// is a rendering decision, so it must not depend on whether babel ran.
/**
 * @brief Implements mep.org_apply_export_gates(lines): drops what each block's `:exports` leaves out.
 * @param L Lua state; arg 1 is the document's lines.
 * @return Number of values pushed (1: the gated document lines).
 */
int l_org_apply_export_gates(lua_State *L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    PushStringArray(L, OrgApplyExportGates(ReadStringArray(L, 1)));
    return 1;
}

namespace {
// Shared by l_org_src_block_at_global below: pushes an OrgSrcBlock as
// the same table shape the original Lua mep_org_src_block_at built.
/**
 * @brief Pushes an OrgSrcBlock onto the Lua stack as a {start_row=,end_row=,lang=,vars=,tangle=,cache=,file=,results_modes=,args_str=,body=} table.
 * @param L Lua state to push onto.
 * @param blk Source block to convert.
 */
void PushOrgSrcBlock(lua_State *L, const OrgSrcBlock &blk) {
    lua_createtable(L, 0, 10);
    lua_pushinteger(L, blk.start_row);
    lua_setfield(L, -2, "start_row");
    lua_pushinteger(L, blk.end_row);
    lua_setfield(L, -2, "end_row");
    if (blk.has_lang) {
        lua_pushlstring(L, blk.lang.data(), blk.lang.size());
    } else {
        lua_pushnil(L);
    }
    lua_setfield(L, -2, "lang");
    lua_createtable(L, 0, static_cast<int>(blk.vars.size()));
    for (const auto &kv : blk.vars) {
        lua_pushlstring(L, kv.second.data(), kv.second.size());
        lua_setfield(L, -2, kv.first.c_str());
    }
    lua_setfield(L, -2, "vars");
    if (blk.has_tangle) {
        lua_pushlstring(L, blk.tangle.data(), blk.tangle.size());
    } else {
        lua_pushnil(L);
    }
    lua_setfield(L, -2, "tangle");
    if (blk.has_cache) {
        lua_pushlstring(L, blk.cache.data(), blk.cache.size());
    } else {
        lua_pushnil(L);
    }
    lua_setfield(L, -2, "cache");
    if (blk.has_file) {
        lua_pushlstring(L, blk.file.data(), blk.file.size());
    } else {
        lua_pushnil(L);
    }
    lua_setfield(L, -2, "file");
    lua_createtable(L, 0, static_cast<int>(blk.results_modes.size()));
    for (const std::string &m : blk.results_modes) {
        lua_pushboolean(L, true);
        lua_setfield(L, -2, m.c_str());
    }
    lua_setfield(L, -2, "results_modes");
    lua_pushlstring(L, blk.args_str.data(), blk.args_str.size());
    lua_setfield(L, -2, "args_str");
    lua_pushlstring(L, blk.own_args_str.data(), blk.own_args_str.size());
    lua_setfield(L, -2, "own_args_str");
    lua_pushlstring(L, blk.begin_line.data(), blk.begin_line.size());
    lua_setfield(L, -2, "begin_line");
    lua_pushlstring(L, blk.name.data(), blk.name.size());
    lua_setfield(L, -2, "name");
    lua_pushlstring(L, blk.body.data(), blk.body.size());
    lua_setfield(L, -2, "body");
}
}  // namespace

// mep_org_src_block_at(row) -> {start_row=,end_row=,lang=,vars=,
// tangle=,cache=,file=,results_modes=,args_str=,body=} or nil: see
// Editor::OrgSrcBlockAt. Bare global, same reason as the Org-0/
// mep_lsp_*/mep_org_resolve_path/mep_org_bib_cite_at_cursor primitives
// -- kBuiltinOrgPolyglot shares this exact name.
/**
 * @brief Implements the bare global mep_org_src_block_at(row): finds the babel source block containing a given row.
 * @param L Lua state; arg 1 is the row to check.
 * @return Number of values pushed (1: the source block table, or nil if row isn't inside one).
 */
int l_org_src_block_at_global(lua_State *L) {
    int row = static_cast<int>(luaL_checkinteger(L, 1));
    OrgSrcBlock blk = GetEditor(L)->OrgSrcBlockAt(row);
    if (!blk.found) {
        lua_pushnil(L);
        return 1;
    }
    PushOrgSrcBlock(L, blk);
    return 1;
}

// mep_ai_json_encode(v) -> compact JSON string: see LuaToJson/Json::dump.
// Bare global (not a mep.* field, matching the original's own bare-
// global name) -- kBuiltinAi and kBuiltinLeetcode (two separate
// DoString chunks) both call this by its bare-global name.
/**
 * @brief Implements the bare global mep_ai_json_encode(v): encodes a Lua value as a compact JSON string.
 * @param L Lua state; arg 1 is the Lua value to encode.
 * @return Number of values pushed (1: the JSON string).
 */
int l_ai_json_encode_global(lua_State *L) {
    Json v = LuaToJson(L, 1);
    std::string out = v.dump();
    lua_pushlstring(L, out.data(), out.size());
    return 1;
}

// mep_ai_json_decode(s) -> decoded Lua value, or nil on malformed input:
// see Json::Parse/PushJsonNilNull. Bare global, same reason as
// mep_ai_json_encode above. Uses PushJsonNilNull (not PushJson) so JSON
// null decodes to plain Lua nil, matching the original hand-rolled
// decoder's own behavior exactly (see PushJsonNilNull's own comment).
/**
 * @brief Implements the bare global mep_ai_json_decode(s): decodes a JSON string into a Lua value, with JSON null becoming Lua nil.
 * @param L Lua state; arg 1 is the JSON string to decode.
 * @return Number of values pushed (1: the decoded Lua value, or nil if s is malformed JSON).
 */
int l_ai_json_decode_global(lua_State *L) {
    const char *s = luaL_checkstring(L, 1);
    Json v;
    if (!Json::Parse(s, &v)) {
        lua_pushnil(L);
        return 1;
    }
    PushJsonNilNull(L, v);
    return 1;
}

// mep_lsp_word_at_cursor() -> word string or nil: see Editor::LspWordAtCursor.
/**
 * @brief Implements the bare global mep_lsp_word_at_cursor(): reads the identifier word under the cursor.
 * @param L Lua state.
 * @return Number of values pushed (1: the word string, or nil if the cursor isn't over a word).
 */
int l_lsp_word_at_cursor(lua_State *L) {
    std::pair<bool, std::string> result = GetEditor(L)->LspWordAtCursor();
    if (!result.first) {
        lua_pushnil(L);
    } else {
        lua_pushlstring(L, result.second.data(), result.second.size());
    }
    return 1;
}

// mep_lsp_apply_text_edit(e): e = {range={start={line=,character=},
// ['end']={line=,character=}}, newText=}: see Editor::LspApplyTextEdit.
/**
 * @brief Implements the bare global mep_lsp_apply_text_edit(e): applies a single LSP TextEdit to the current buffer.
 * @param L Lua state; arg 1 is an LSP-shaped {range={start={line=,character=},['end']={line=,character=}}, newText=} table.
 * @return Number of values pushed (0).
 */
int l_lsp_apply_text_edit(lua_State *L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    lua_getfield(L, 1, "range");
    lua_getfield(L, -1, "start");
    lua_getfield(L, -1, "line");
    int start_line = static_cast<int>(luaL_checkinteger(L, -1));
    lua_pop(L, 1);
    lua_getfield(L, -1, "character");
    int start_char = static_cast<int>(luaL_checkinteger(L, -1));
    lua_pop(L, 2);  // pop start table, character
    lua_getfield(L, -1, "end");
    lua_getfield(L, -1, "line");
    int end_line = static_cast<int>(luaL_checkinteger(L, -1));
    lua_pop(L, 1);
    lua_getfield(L, -1, "character");
    int end_char = static_cast<int>(luaL_checkinteger(L, -1));
    lua_pop(L, 2);  // pop end table, character
    lua_pop(L, 1);  // pop range table
    lua_getfield(L, 1, "newText");
    const char *new_text = luaL_checkstring(L, -1);
    lua_pop(L, 1);
    GetEditor(L)->LspApplyTextEdit(start_line, start_char, end_line, end_char, new_text);
    return 0;
}

namespace {
// Reads one LSP TextEdit-shaped table (already on top of the stack) into
// an Editor::LspTextEdit. Shared by l_lsp_apply_edits_current_buffer
// below.
/**
 * @brief Reads an LSP TextEdit-shaped table at the given stack index into an Editor::LspTextEdit.
 * @param L Lua state to read from.
 * @param idx Stack index of the {range={start={line=,character=},['end']={line=,character=}}, newText=} table.
 * @return The parsed text edit.
 */
Editor::LspTextEdit ReadLspTextEdit(lua_State *L, int idx) {
    Editor::LspTextEdit e;
    lua_getfield(L, idx, "range");
    lua_getfield(L, -1, "start");
    lua_getfield(L, -1, "line");
    e.start_line = static_cast<int>(luaL_checkinteger(L, -1));
    lua_pop(L, 1);
    lua_getfield(L, -1, "character");
    e.start_char = static_cast<int>(luaL_checkinteger(L, -1));
    lua_pop(L, 2);
    lua_getfield(L, -1, "end");
    lua_getfield(L, -1, "line");
    e.end_line = static_cast<int>(luaL_checkinteger(L, -1));
    lua_pop(L, 1);
    lua_getfield(L, -1, "character");
    e.end_char = static_cast<int>(luaL_checkinteger(L, -1));
    lua_pop(L, 2);
    lua_pop(L, 1);
    lua_getfield(L, idx, "newText");
    e.new_text = luaL_checkstring(L, -1);
    lua_pop(L, 1);
    return e;
}
}  // namespace

// mep_lsp_apply_edits_current_buffer({e1, e2, ...}): see
// Editor::LspApplyEditsCurrentBuffer.
/**
 * @brief Implements the bare global mep_lsp_apply_edits_current_buffer({e1, e2, ...}): applies a batch of LSP TextEdits to the current buffer.
 * @param L Lua state; arg 1 is a Lua array of LSP TextEdit-shaped tables.
 * @return Number of values pushed (0).
 */
int l_lsp_apply_edits_current_buffer(lua_State *L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    std::vector<Editor::LspTextEdit> edits;
    lua_Integer n = static_cast<lua_Integer>(lua_rawlen(L, 1));
    for (lua_Integer i = 1; i <= n; i++) {
        lua_rawgeti(L, 1, i);
        edits.push_back(ReadLspTextEdit(L, -1));
        lua_pop(L, 1);
    }
    GetEditor(L)->LspApplyEditsCurrentBuffer(std::move(edits));
    return 0;
}

// mep.lsp_diag_wrap(text, width) -> array of wrapped lines: see LspDiagWrap.
/**
 * @brief Implements mep.lsp_diag_wrap(text, width): word-wraps LSP diagnostic text to a given column width.
 * @param L Lua state; arg 1 is the diagnostic text, arg 2 is the wrap width.
 * @return Number of values pushed (1: the array of wrapped lines).
 */
int l_lsp_diag_wrap(lua_State *L) {
    const char *text = luaL_checkstring(L, 1);
    int width = static_cast<int>(luaL_checkinteger(L, 2));
    std::vector<std::string> lines = LspDiagWrap(text, width);
    PushStringArray(L, lines);
    return 1;
}

// mep_org_resolve_path(path) -> resolved path: see Editor::OrgResolvePath.
// Bare global, same reason as the Org-0/mep_lsp_* primitives.
/**
 * @brief Implements the bare global mep_org_resolve_path(path): resolves an org file/link path relative to the current buffer.
 * @param L Lua state; arg 1 is the path to resolve.
 * @return Number of values pushed (1: the resolved path string).
 */
int l_org_resolve_path_global(lua_State *L) {
    const char *path = luaL_checkstring(L, 1);
    std::string resolved = GetEditor(L)->OrgResolvePath(path);
    lua_pushlstring(L, resolved.data(), resolved.size());
    return 1;
}

// mep_org_doc_dir() -> the current document's own directory: see
// Editor::OrgDocumentDir. Bare global, same reason as
// mep_org_resolve_path -- kBuiltinOrgBabel/kBuiltinOrgExport/
// kBuiltinOrgBib are separate DoString chunks that each need it.
/**
 * @brief Implements the bare global mep_org_doc_dir(): the absolute directory of the current buffer's file.
 * @param L Lua state.
 * @return Number of values pushed (1: the directory string).
 */
int l_org_doc_dir_global(lua_State *L) {
    std::string dir = GetEditor(L)->OrgDocumentDir();
    lua_pushlstring(L, dir.data(), dir.size());
    return 1;
}

// mep_org_doc_base() -> the current document's extension-less absolute
// path: see Editor::OrgDocumentBase. Bare global, same reason as
// mep_org_doc_dir.
/**
 * @brief Implements the bare global mep_org_doc_base(): the current document's absolute path with ".org" stripped.
 * @param L Lua state.
 * @return Number of values pushed (1: the base path string).
 */
int l_org_doc_base_global(lua_State *L) {
    std::string base = GetEditor(L)->OrgDocumentBase();
    lua_pushlstring(L, base.data(), base.size());
    return 1;
}

// mep.org_image_scan(): see Editor::OrgImageScan.
/**
 * @brief Implements mep.org_image_scan(): scans the current org buffer for image links to render inline.
 * @param L Lua state.
 * @return Number of values pushed (0).
 */
int l_org_image_scan(lua_State *L) {
    GetEditor(L)->OrgImageScan();
    return 0;
}

// mep_lsp_filetype(fname) -> extension string or nil: see LspFiletype
// (editor.h/.cpp). Bare global, same reason as the Org-0 primitives
// above.
/**
 * @brief Implements the bare global mep_lsp_filetype(fname): maps a filename to its LSP filetype/extension identifier.
 * @param L Lua state; arg 1 is the filename.
 * @return Number of values pushed (1: the filetype string, or nil if unrecognized).
 */
int l_lsp_filetype_global(lua_State *L) {
    const char *fname = luaL_checkstring(L, 1);
    std::string ft = LspFiletype(fname);
    if (ft.empty()) {
        lua_pushnil(L);
    } else {
        lua_pushlstring(L, ft.data(), ft.size());
    }
    return 1;
}

// mep_lsp_abspath(fname) -> absolute path string: see LspAbspath.
/**
 * @brief Implements the bare global mep_lsp_abspath(fname): converts a filename into an absolute path.
 * @param L Lua state; arg 1 is the filename to resolve.
 * @return Number of values pushed (1: the absolute path string).
 */
int l_lsp_abspath_global(lua_State *L) {
    const char *fname = luaL_checkstring(L, 1);
    std::string ap = LspAbspath(fname);
    lua_pushlstring(L, ap.data(), ap.size());
    return 1;
}

// mep.git_gutter_refresh_native(base): see Editor::GitGutterRefresh.
// kBuiltinGit's own mep.git_gutter_refresh (main.cpp) is a one-line
// wrapper threading mep.git_gutter_base through.
/**
 * @brief Implements mep.git_gutter_refresh_native(base): recomputes the git diff gutter markers against a base ref.
 * @param L Lua state; arg 1 is the git base ref/commit to diff against.
 * @return Number of values pushed (0).
 */
int l_git_gutter_refresh_native(lua_State *L) {
    const char *base = luaL_checkstring(L, 1);
    GetEditor(L)->GitGutterRefresh(base);
    return 0;
}

// mep.git_gutter_tick(base, line_hl): see Editor::GitGutterTick -- the
// per-frame driver behind mep.git_gutter_auto, cheap enough to call
// unconditionally (it does its own staleness check and debounce).
/**
 * @brief Implements mep.git_gutter_tick(base, line_hl): re-diffs the current buffer only when its cached git-gutter diff is stale.
 * @param L Lua state; arg 1 is the base ref, arg 2 whether hunk rows also get a whole-line tint.
 * @return Number of values pushed (0).
 */
int l_git_gutter_tick(lua_State *L) {
    const char *base = luaL_checkstring(L, 1);
    GetEditor(L)->GitGutterTick(base, lua_toboolean(L, 2) != 0);
    return 0;
}

// mep.git_gutter_invalidate(): see Editor::GitGutterInvalidate -- for
// when the repository moved under unchanged buffer text (commit,
// checkout, stage/unstage from the git panel).
/**
 * @brief Implements mep.git_gutter_invalidate(): marks every buffer's cached git-gutter diff stale.
 * @param L Lua state.
 * @return Number of values pushed (0).
 */
int l_git_gutter_invalidate(lua_State *L) {
    GetEditor(L)->GitGutterInvalidate();
    return 0;
}

// mep.git_gutter_clear(): see Editor::GitGutterClear -- drops the marks
// in *every* buffer, not just the current one, which is what turning the
// gutter off has to do.
/**
 * @brief Implements mep.git_gutter_clear(): removes every buffer's git-gutter marks.
 * @param L Lua state.
 * @return Number of values pushed (0).
 */
int l_git_gutter_clear(lua_State *L) {
    GetEditor(L)->GitGutterClear();
    return 0;
}

// mep.git_gutter_summary() -> "+3 ~1 -2" (or "" for a clean/undiffed
// buffer): see Editor::GitGutterSummary, for a statusline segment.
/**
 * @brief Implements mep.git_gutter_summary(): the current buffer's added/changed/removed line counts as a short string.
 * @param L Lua state.
 * @return Number of values pushed (1: the summary string, "" when there is nothing to report).
 */
int l_git_gutter_summary(lua_State *L) {
    std::string s = GetEditor(L)->GitGutterSummary();
    lua_pushlstring(L, s.data(), s.size());
    return 1;
}

// mep.git_next_hunk_row()/mep.git_prev_hunk_row() -> 1-indexed row or
// nil: see Editor::GitNextHunkRow/GitPrevHunkRow.
/**
 * @brief Implements mep.git_next_hunk_row(): finds the row of the next git diff hunk after the cursor.
 * @param L Lua state.
 * @return Number of values pushed (1: the 1-indexed row, or nil if there is none).
 */
int l_git_next_hunk_row(lua_State *L) {
    int row = GetEditor(L)->GitNextHunkRow();
    if (row <= 0) {
        lua_pushnil(L);
    } else {
        lua_pushinteger(L, row);
    }
    return 1;
}
/**
 * @brief Implements mep.git_prev_hunk_row(): finds the row of the previous git diff hunk before the cursor.
 * @param L Lua state.
 * @return Number of values pushed (1: the 1-indexed row, or nil if there is none).
 */
int l_git_prev_hunk_row(lua_State *L) {
    int row = GetEditor(L)->GitPrevHunkRow();
    if (row <= 0) {
        lua_pushnil(L);
    } else {
        lua_pushinteger(L, row);
    }
    return 1;
}

// mep.git_preview_hunk_text() -> text or nil: see Editor::GitPreviewHunkText.
/**
 * @brief Implements mep.git_preview_hunk_text(): builds the preview text for the git diff hunk at the cursor.
 * @param L Lua state.
 * @return Number of values pushed (1: the preview text, or nil if the cursor isn't in a hunk).
 */
int l_git_preview_hunk_text(lua_State *L) {
    std::pair<bool, std::string> r = GetEditor(L)->GitPreviewHunkText();
    if (!r.first) {
        lua_pushnil(L);
    } else {
        lua_pushlstring(L, r.second.data(), r.second.size());
    }
    return 1;
}

// mep.git_reset_hunk_native(base): see Editor::GitResetHunk.
/**
 * @brief Implements mep.git_reset_hunk_native(base): reverts the git diff hunk at the cursor back to its base-ref content.
 * @param L Lua state; arg 1 is the git base ref/commit to reset the hunk against.
 * @return Number of values pushed (0).
 */
int l_git_reset_hunk_native(lua_State *L) {
    const char *base = luaL_checkstring(L, 1);
    GetEditor(L)->GitResetHunk(base);
    return 0;
}

// mep.git_stage_hunk(): see Editor::GitStageHunk. Bound directly, no wrapper.
/**
 * @brief Implements mep.git_stage_hunk(): stages the git diff hunk at the cursor.
 * @param L Lua state.
 * @return Number of values pushed (0).
 */
int l_git_stage_hunk(lua_State *L) {
    GetEditor(L)->GitStageHunk();
    return 0;
}

/**
 * @brief Implements mep.lsp_symbols_flatten(syms): flattens a nested LSP DocumentSymbol/SymbolInformation tree into a flat list of display rows.
 * @param L Lua state; arg 1 is the Lua table of LSP symbols (as decoded from the server's response).
 * @return Number of values pushed (1: the array of {row=,text=} tables, one per flattened symbol).
 */
int l_lsp_symbols_flatten(lua_State *L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    Json syms = LuaToJson(L, 1);
    std::vector<LspSymbolRow> rows;
    FlattenLspSymbols(syms, 0, &rows);
    lua_createtable(L, static_cast<int>(rows.size()), 0);
    for (size_t i = 0; i < rows.size(); i++) {
        lua_createtable(L, 0, 2);
        lua_pushinteger(L, rows[i].row + 1);
        lua_setfield(L, -2, "row");
        lua_pushlstring(L, rows[i].text.data(), rows[i].text.size());
        lua_setfield(L, -2, "text");
        lua_rawseti(L, -2, static_cast<int>(i + 1));
    }
    return 1;
}

// Persisted babel result cache (NVIM_PARITY_PLAN.md Phase 34 follow-up:
// on-disk `:cache yes` persistence -- previously in-memory only, lost on
// restart). Stored at $XDG_DATA_HOME/mep/babel_cache.json as
// {"entries": {cache_key: [line, ...]}}, same MepDataDir()/ReadJsonFile/
// WriteJsonFile convention as the persisted project list
// (Editor::ListProjects/AddProject above) and the same generic
// PushJson/LuaToJson marshaling LSP already uses -- the cache is just an
// arbitrary Lua table (string key -> array of strings) from this side of
// the boundary, so no bespoke per-field (de)serialization is needed.
// Native-only, like the rest of persist.h; the wasm build's babel cache
// stays in-memory-only for the session, unchanged from before this
// change.
#if !defined(__EMSCRIPTEN__)
namespace {
/**
 * @brief Returns the on-disk path of the persisted babel result cache file.
 * @return Path to babel_cache.json under the mep data directory.
 */
std::string BabelCachePath() { return MepDataDir() + "/babel_cache.json"; }
}  // namespace
#endif

/**
 * @brief Implements mep.babel_cache_load(): loads the persisted babel result cache from disk.
 * @param L Lua state.
 * @return Number of values pushed (1: the cache's "entries" table, or an empty table if there is no persisted cache -- native build only; the wasm build has no on-disk cache and always returns empty).
 */
int l_babel_cache_load(lua_State *L) {
#if !defined(__EMSCRIPTEN__)
    Json doc;
    if (ReadJsonFile(BabelCachePath(), &doc) && doc.is_object()) {
        const Json &entries = doc.get("entries");
        if (entries.is_object()) {
            PushJson(L, entries);
            return 1;
        }
    }
#endif
    lua_newtable(L);
    return 1;
}

/**
 * @brief Implements mep.babel_cache_save(entries): persists the babel result cache to disk (a no-op on the wasm build).
 * @param L Lua state; arg 1 is the cache's {cache_key: [line, ...]} entries table.
 * @return Number of values pushed (0).
 */
int l_babel_cache_save(lua_State *L) {
#if !defined(__EMSCRIPTEN__)
    luaL_checktype(L, 1, LUA_TTABLE);
    Json doc = Json::Object();
    doc["entries"] = LuaToJson(L, 1);
    WriteJsonFile(BabelCachePath(), doc);
#endif
    return 0;
}

// Persisted pane-header Run button config (RUNBUTTON_PLAN): per-project
// overrides -- compiler/interpreter and extra flags (pkg-config output
// and the like) a user typed into the Run button's right-click Setup
// popup -- keyed by project root (mep.getcwd()) so a project's flags
// don't leak into an unrelated one. Stored at $XDG_DATA_HOME/mep/
// run_config.json as {"entries": {project_root: {ext: {...}}}}, same
// MepDataDir()/ReadJsonFile/WriteJsonFile/PushJson/LuaToJson convention
// as the babel cache just above -- the whole table is an opaque Lua
// value from this side of the boundary (kBuiltinRunButton, main.cpp),
// so no bespoke per-field (de)serialization is needed here either.
#if !defined(__EMSCRIPTEN__)
namespace {
/**
 * @brief Returns the on-disk path of the persisted Run button config file.
 * @return Path to run_config.json under the mep data directory.
 */
std::string RunConfigPath() { return MepDataDir() + "/run_config.json"; }
}  // namespace
#endif

/**
 * @brief Implements mep.run_config_load(): loads the persisted Run button config from disk.
 * @param L Lua state.
 * @return Number of values pushed (1: the config's "entries" table, or an empty table if there is no persisted config -- native build only; the wasm build always returns empty).
 */
int l_run_config_load(lua_State *L) {
#if !defined(__EMSCRIPTEN__)
    Json doc;
    if (ReadJsonFile(RunConfigPath(), &doc) && doc.is_object()) {
        const Json &entries = doc.get("entries");
        if (entries.is_object()) {
            PushJson(L, entries);
            return 1;
        }
    }
#endif
    lua_newtable(L);
    return 1;
}

/**
 * @brief Implements mep.run_config_save(entries): persists the Run button config to disk (a no-op on the wasm build).
 * @param L Lua state; arg 1 is the config's {project_root: {ext: {...}}} entries table.
 * @return Number of values pushed (0).
 */
int l_run_config_save(lua_State *L) {
#if !defined(__EMSCRIPTEN__)
    luaL_checktype(L, 1, LUA_TTABLE);
    Json doc = Json::Object();
    doc["entries"] = LuaToJson(L, 1);
    WriteJsonFile(RunConfigPath(), doc);
#endif
    return 0;
}

// --- The Settings panel's store -------------------------------------------
//
// Everything the Settings panel changes lands here, in one JSON file of
// {option name: value}, and is re-applied on the next launch *after*
// init.lua has run (see main.cpp's startup sequence) so a value the user
// just clicked always wins over a stale assignment in their config.
//
// The panel deliberately does NOT write init.lua. A mep config is
// imperative Lua -- it can stat files and set options conditionally -- so
// a GUI that rewrote it would have to edit assignments inside arbitrary
// control flow, and would sooner or later mangle a working config. Two
// stores with a documented precedence is the honest arrangement: init.lua
// owns logic, this file owns "what the user last picked in the panel".
//
// Same opaque-table round trip as the Run button config above (LuaToJson /
// PushJson), so the panel's schema can grow a row without any C++ change.
#if !defined(__EMSCRIPTEN__)
namespace {
/**
 * @brief Returns the on-disk path of the Settings panel's persisted values.
 * @return Path to settings.json under the mep data directory.
 */
std::string SettingsStorePath() { return MepDataDir() + "/settings.json"; }
}  // namespace
#endif

/**
 * @brief Implements mep.settings_load(): reads the Settings panel's persisted values.
 * @param L Lua state.
 * @return Number of values pushed (1: the {option: value} table, empty when nothing is persisted or the
 *         file is unreadable/corrupt -- a bad file degrades to defaults rather than failing startup).
 */
int l_settings_load(lua_State *L) {
#if !defined(__EMSCRIPTEN__)
    Json doc;
    if (ReadJsonFile(SettingsStorePath(), &doc) && doc.is_object()) {
        const Json &values = doc.get("values");
        if (values.is_object()) {
            PushJson(L, values);
            return 1;
        }
    }
#endif
    lua_newtable(L);
    return 1;
}

/**
 * @brief Implements mep.settings_save(values): persists the Settings panel's values (a no-op under wasm).
 * @param L Lua state; arg 1 is the {option: value} table.
 * @return Number of values pushed (1: true on success, false when the write failed).
 *
 * Atomic (WriteJsonFileAtomic): this one file holds every preference the user has set, so a crash
 * part-way through rewriting it must not be able to empty it. Writes even under `--no-session`,
 * which suppresses *session* state (window geometry, layouts) -- an explicit click in a Settings
 * panel is not session state, and silently discarding it would be the wrong surprise.
 */
int l_settings_save(lua_State *L) {
#if !defined(__EMSCRIPTEN__)
    luaL_checktype(L, 1, LUA_TTABLE);
    Json doc = Json::Object();
    doc["values"] = LuaToJson(L, 1);
    lua_pushboolean(L, WriteJsonFileAtomic(SettingsStorePath(), doc) ? 1 : 0);
#else
    lua_pushboolean(L, 0);
#endif
    return 1;
}

// mep.set_option(name) -> string: the CURRENT value of a vim-style `:set`
// option, as the string the Settings popup shows and sends back.
//
// `:set` options are a separate family from mep.opt (they are plain C++
// fields on Editor, written only by the `:set` ex-command), and until now
// nothing could read one back from Lua -- so a settings panel could offer
// them but not show what they were. One lookup covers the family rather
// than a binding per option; applying a value is still just
// mep.cmd('set ...'), which already takes effect immediately.
/**
 * @brief Implements mep.set_option(name): reads a `:set` option's current value as a string.
 * @param L Lua state; arg 1 is the option name ("number", "wrap", "textwidth", ...).
 * @return Number of values pushed (1: "on"/"off" for a boolean, the number as a string for a numeric
 *         one, or nil for an unknown name).
 */
int l_set_option(lua_State *L) {
    const std::string name = luaL_checkstring(L, 1);
    Editor *ed = GetEditor(L);
    /** @brief Pushes a boolean `:set` value in the popup's own on/off spelling. */
    auto push_bool = [L](bool v) { lua_pushstring(L, v ? "on" : "off"); };
    if (name == "number" || name == "nu") {
        push_bool(ed->ShowLineNumbers());
    } else if (name == "relativenumber" || name == "rnu") {
        push_bool(ed->ShowRelativeNumbers());
    } else if (name == "cursorline" || name == "cul") {
        push_bool(ed->ShowCursorLine());
    } else if (name == "wrap") {
        push_bool(ed->Wrap());
    } else if (name == "textwidth" || name == "tw") {
        lua_pushstring(L, std::to_string(ed->TextWidth()).c_str());
    } else if (name == "pdfautoreload" || name == "par") {
        push_bool(ed->PdfAutoReload());
    } else {
        lua_pushnil(L);
    }
    return 1;
}

// mep.settings_open(specs, on_change): opens the typed-settings popup on
// mep's own preferences. `specs` is an array of row tables:
//   {key=, label=, kind='choice'|'number'|'text'|'switch', value=,
//    section=, hint=, choices={...}, min=, max=, step=, default=,
//    list=, labels={...}, groups={...}, preview=, allow_custom=, wide=}
// `value` is the option's CURRENT value as a string, "" meaning unset (the
// popup draws that as "--"). on_change(key, value, commit) fires per row:
// commit=true means "apply and save", commit=false means "apply only" --
// a drop-down's live preview, where a value is being tried on rather than
// chosen, so moving over 20 colour schemes re-tints the UI 20 times and
// writes settings.json none. The Lua side owns both, so nothing about
// which options exist or how they are stored lives in C++.
//
// The second group of fields is presentation, and all of it is optional:
//   list          pick from a list that opens over the panel, instead of
//                 stepping the value in place with Ctrl-N/Ctrl-P
//   labels        display text per `choices` entry (a model id is not
//                 what a person recognises the model by)
//   groups        a heading above an entry, "" to continue the previous
//                 one -- "Anthropic" / "OpenAI" over a model list
//   preview       apply each choice as the highlight moves; Escape then
//                 cancels and puts the original back
//   allow_custom  a filter matching no choice commits as typed, for a
//                 list that cannot be exhaustive (OpenAI-compatible
//                 servers have their own model names)
//   wide          draw a text row as a wrapped box across the panel's
//                 width, for a value that is prose rather than a word
//
// The widget is the one org blocks use for their header arguments (see
// Editor::BeginSettingsPanel): dropdowns cycled with Ctrl-N/Ctrl-P,
// stepped numbers, text fields, section headings and a per-row hint.
/**
 * @brief Implements mep.settings_open(specs, on_change): opens the typed-settings popup on mep's preferences.
 * @param L Lua state; arg 1 the array of row specs, optional arg 2 an on_change(key, value) function.
 * @return Number of values pushed (0).
 */
int l_settings_open(lua_State *L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    int on_change_ref = 0;
    if (lua_gettop(L) >= 2 && lua_isfunction(L, 2)) {
        lua_pushvalue(L, 2);
        on_change_ref = luaL_ref(L, LUA_REGISTRYINDEX);
    }

    std::vector<SettingRow> rows;
    const lua_Integer n = static_cast<lua_Integer>(lua_rawlen(L, 1));
    for (lua_Integer i = 1; i <= n; i++) {
        lua_rawgeti(L, 1, i);
        if (!lua_istable(L, -1)) {
            lua_pop(L, 1);
            continue;
        }
        SettingRow row;

        /** @brief Reads one string field of the row table being converted, with a fallback. */
        auto field_str = [&](const char *name, const char *fallback) {
            lua_getfield(L, -1, name);
            const char *v = lua_tostring(L, -1);
            std::string out = v ? std::string(v) : std::string(fallback);
            lua_pop(L, 1);
            return out;
        };
        /** @brief Reads one number field of the row table being converted, with a fallback. */
        auto field_num = [&](const char *name, double fallback) {
            lua_getfield(L, -1, name);
            const double v = lua_isnumber(L, -1) ? lua_tonumber(L, -1) : fallback;
            lua_pop(L, 1);
            return v;
        };

        row.spec.key = field_str("key", "");
        if (row.spec.key.empty()) {  // a row with no key has nothing to report on change
            lua_pop(L, 1);
            continue;
        }
        row.spec.section = field_str("section", "");
        row.spec.label = field_str("label", row.spec.key.c_str());
        row.spec.hint = field_str("hint", "");
        row.value = field_str("value", "");

        const std::string kind = field_str("kind", "text");
        if (kind == "choice") {
            row.spec.kind = SettingRowKind::kChoice;
        } else if (kind == "number") {
            row.spec.kind = SettingRowKind::kNumber;
        } else if (kind == "switch") {
            row.spec.kind = SettingRowKind::kSwitch;
        } else {
            row.spec.kind = SettingRowKind::kText;
        }

        if (row.spec.kind == SettingRowKind::kNumber) {
            row.spec.min_value = field_num("min", 0.0);
            row.spec.max_value = field_num("max", 0.0);
            row.spec.step = field_num("step", 1.0);
            row.spec.default_value = field_num("default", 0.0);
        }

        lua_getfield(L, -1, "choices");
        if (lua_istable(L, -1)) {
            const lua_Integer cn = static_cast<lua_Integer>(lua_rawlen(L, -1));
            for (lua_Integer c = 1; c <= cn; c++) {
                lua_rawgeti(L, -1, c);
                const char *cv = lua_tostring(L, -1);
                row.spec.choices.emplace_back(cv ? cv : "");
                lua_pop(L, 1);
            }
        }
        lua_pop(L, 1);

        /** @brief Reads one array-of-strings field of the row table being converted. */
        auto field_strings = [&](const char *name, std::vector<std::string> *out) {
            lua_getfield(L, -1, name);
            if (lua_istable(L, -1)) {
                const lua_Integer an = static_cast<lua_Integer>(lua_rawlen(L, -1));
                for (lua_Integer a = 1; a <= an; a++) {
                    lua_rawgeti(L, -1, a);
                    const char *av = lua_tostring(L, -1);
                    out->emplace_back(av ? av : "");
                    lua_pop(L, 1);
                }
            }
            lua_pop(L, 1);
        };
        /** @brief Reads one boolean field of the row table being converted. */
        auto field_bool = [&](const char *name) {
            lua_getfield(L, -1, name);
            const bool v = lua_toboolean(L, -1) != 0;
            lua_pop(L, 1);
            return v;
        };
        // Presentation, all opt-in (see OrgHeaderArgSpec): `list` opens a
        // drop-down instead of cycling in place, `labels`/`groups` give
        // its entries readable names and headings, `preview` applies each
        // as the highlight moves, `allow_custom` lets a filter matching
        // nothing be committed as typed, and `wide` draws a text row as a
        // box across the panel rather than a field in the value column.
        row.spec.list_popup = field_bool("list");
        row.spec.live_preview = field_bool("preview");
        row.spec.allow_custom = field_bool("allow_custom");
        row.spec.wide_text = field_bool("wide");
        field_strings("labels", &row.spec.choice_labels);
        field_strings("groups", &row.spec.choice_groups);

        // A choice row's list must start with "" -- the widget uses the
        // empty first entry as "not set", which is how a setting left to
        // mep's own default stays distinguishable from one explicitly
        // pinned to the same value. Added here so every caller does not
        // have to remember it.
        if (row.spec.kind == SettingRowKind::kChoice &&
            (row.spec.choices.empty() || !row.spec.choices.front().empty())) {
            row.spec.choices.insert(row.spec.choices.begin(), std::string());
            // `labels`/`groups` are positional, so they have to shift with
            // it -- otherwise every label lands one choice off, which is
            // the kind of bug that looks like a bad list rather than a bad
            // index. Only shifted when the caller supplied them at all.
            if (!row.spec.choice_labels.empty()) {
                row.spec.choice_labels.insert(row.spec.choice_labels.begin(), std::string());
            }
            if (!row.spec.choice_groups.empty()) {
                row.spec.choice_groups.insert(row.spec.choice_groups.begin(), std::string());
            }
        }

        rows.push_back(std::move(row));
        lua_pop(L, 1);
    }

    const std::string title = (lua_gettop(L) >= 3 && lua_isstring(L, 3)) ? lua_tostring(L, 3) : "Settings";
    GetEditor(L)->BeginSettingsPanel(std::move(rows), title, on_change_ref);
    return 0;
}

/**
 * @brief Implements mep.settings_path(): the store's path, for the panel's own footer and for help text.
 * @param L Lua state.
 * @return Number of values pushed (1: the path, or "" under wasm / with no data directory).
 */
int l_settings_path(lua_State *L) {
#if !defined(__EMSCRIPTEN__)
    const std::string p = SettingsStorePath();
    lua_pushlstring(L, p.data(), p.size());
#else
    lua_pushliteral(L, "");
#endif
    return 1;
}

// --- LSP client (NVIM_PARITY_PLAN.md Part V Phase 20) ----------------------
//
// A Content-Length-framed JSON-RPC 2.0 client over Phase 1's Job
// subsystem, using Job's *raw* (unsplit) stdout mode rather than its
// line-buffered one. Line buffering was the first approach tried, on the
// theory that a compact-JSON message body never contains a raw newline
// byte so it'd always arrive as exactly one "line" -- true, but it missed
// that the *wire format itself* has no trailing newline after a body, so
// back-to-back messages sent with no gap (lua-language-server sends
// several notifications immediately on startup) get silently concatenated
// by line-splitting into one corrupt, unparseable "line": message 1's
// body immediately followed by message 2's "Content-Length: N" header,
// both on what line-splitting sees as a single line. Caught during
// verification (a debug trace of the exact bytes crossing the pipe showed
// the concatenation directly). Fixed by parsing Content-Length framing
// against a raw byte accumulator instead, which is what a byte-count-
// framed protocol actually calls for.
struct LspClientState {
    LuaEnv *env = nullptr;
    int client_id = 0;      // set right after JobManager::Spawn (l_lsp_start) or
                             // TcpJsonRpcManager::Connect (l_lsp_connect) returns
    std::string buffer;     // raw bytes accumulated, header+body(es) consumed as they complete
    int expected_len = -1;  // -1 = still accumulating headers for the next message
    int next_request_id = 1;
    std::unordered_map<int, int> pending;                    // request id -> Lua callback ref
    std::unordered_map<std::string, int> notification_refs;  // method -> Lua callback ref
    // method -> Lua callback ref, for server-initiated *requests* (they
    // carry both "id" and "method", unlike a plain notification) -- e.g.
    // DAP's runInTerminal. See DispatchLspMessage's request branch below.
    std::unordered_map<std::string, int> request_refs;
    // True for a DAP client (mep.lsp_start/lsp_connect's `dap` opt).
    // Real-adapter testing (spawning an actual lldb-dap and sending it a
    // JSON-RPC-2.0-shaped `initialize`) turned up a genuine, previously
    // unverified protocol mismatch: only the Content-Length *header*
    // framing is shared between LSP and DAP -- the JSON body underneath
    // is a completely different shape. LSP: {jsonrpc, id, method, params}
    // requests, responses keyed by "id". DAP: {seq, type: "request",
    // command, arguments} requests; {seq, type: "response", request_seq,
    // success, command, body} responses; {seq, type: "event", event,
    // body} server-initiated events -- no "jsonrpc"/"method"/"id" fields
    // at all. l_lsp_request/DispatchLspMessage below branch on this flag
    // to build/parse the right shape; every other part of this client
    // (framing, buffering, the pending/notification_refs/request_refs
    // maps, JobManager vs. TcpJsonRpcManager transport selection) is
    // unaffected and stays shared between LSP and DAP.
    bool dap_mode = false;
};

std::unordered_map<int, std::shared_ptr<LspClientState>> g_lsp_clients;

/**
 * @brief Serializes a JSON-RPC message and wraps it in LSP's Content-Length header framing for transmission.
 * @param msg JSON-RPC message to frame.
 * @return The complete "Content-Length: N\r\n\r\n<body>" byte string ready to write to the server's stdin.
 */
std::string LspFrame(const Json &msg) {
    std::string body = msg.dump();
    return "Content-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body;
}

/**
 * @brief Writes a framed JSON-RPC message to a client's transport -- a spawned
 * process's stdin (JobManager) or a raw TCP socket (TcpJsonRpcManager),
 * chosen by whether `client_id` falls in the kTcpClientIdBase+ range
 * TcpJsonRpcManager::Connect hands out. The only place either manager's
 * write path is called from, so every caller (requests, notifications,
 * and DispatchLspMessage's own auto-responses to server requests) is
 * transport-agnostic.
 * @param client_id Id of the target LSP/DAP client.
 * @param framed Already Content-Length-framed bytes (see LspFrame).
 */
void SendLspRaw(int client_id, const std::string &framed) {
    if (client_id >= kTcpClientIdBase) {
        TcpJsonRpcManager::Instance().Send(client_id, framed);
    } else {
        JobManager::Instance().WriteStdin(client_id, framed);
    }
}

/**
 * @brief Parses one complete DAP message (see LspClientState::dap_mode) and
 * routes it to the matching pending-request callback (a "response", matched
 * by request_seq), event handler (an "event"), or request handler (a
 * server-initiated "request", answered with a synthesized DAP response).
 * A response/event handler is called with a normalized {result=...} or
 * {error={message=...}} table (response) or the event's own body (event) --
 * the same shape kBuiltinDap's Lua already expects from the LSP path, so
 * that code needs no transport-aware branching of its own.
 * @param state DAP client state whose pending requests/notification/request handlers are consulted.
 * @param msg Parsed DAP message.
 */
void DispatchDapMessage(LspClientState &state, const Json &msg) {
    std::string type = msg.contains("type") ? msg.get("type").as_string("") : "";
    if (type == "response") {
        int request_seq = msg.contains("request_seq") ? msg.get("request_seq").as_int(-1) : -1;
        auto it = state.pending.find(request_seq);
        if (it == state.pending.end()) return;
        int ref = it->second;
        state.pending.erase(it);
        Json normalized = Json::Object();
        if (msg.contains("success") ? msg.get("success").as_bool(true) : true) {
            normalized["result"] = msg.contains("body") ? msg.get("body") : Json::Object();
        } else {
            Json err = Json::Object();
            err["message"] = msg.contains("message") ? msg.get("message") : Json("DAP request failed");
            normalized["error"] = err;
        }
        state.env->CallRefWithJson(ref, normalized);
        state.env->UnrefFunction(ref);
    } else if (type == "event") {
        const std::string &event = msg.contains("event") ? msg.get("event").as_string() : std::string();
        auto it = state.notification_refs.find(event);
        if (it != state.notification_refs.end()) {
            state.env->CallRefWithJson(it->second, msg.contains("body") ? msg.get("body") : Json::Object());
        }
    } else if (type == "request") {
        // Server-initiated request (e.g. runInTerminal) -- DAP requires a
        // response here too, same reasoning as the LSP path's request
        // branch below: always answer, with {} if no handler is registered.
        const std::string &command = msg.contains("command") ? msg.get("command").as_string() : std::string();
        Json arguments = msg.contains("arguments") ? msg.get("arguments") : Json::Object();
        auto it = state.request_refs.find(command);
        Json result = it != state.request_refs.end() ? state.env->CallRefWithJsonReturningJson(it->second, arguments)
                                                       : Json::Object();
        Json response = Json::Object();
        response["seq"] = Json(state.next_request_id++);
        response["type"] = Json("response");
        response["request_seq"] = msg.contains("seq") ? msg.get("seq") : Json(0);
        response["success"] = Json(true);
        response["command"] = Json(command);
        response["body"] = result;
        SendLspRaw(state.client_id, LspFrame(response));
    }
}

/**
 * @brief Parses one complete JSON-RPC message body and routes it to the matching
 * pending-request callback, notification handler, or (for a server-initiated
 * *request* -- both "id" and "method" present) request handler, writing a
 * JSON-RPC response back for the latter. Dispatches to DispatchDapMessage
 * instead when the client is in DAP mode (see LspClientState::dap_mode) --
 * DAP and LSP share Content-Length framing but not the JSON body shape.
 * @param state LSP client state whose pending requests/notification/request handlers are consulted; silently returns if body doesn't parse as JSON.
 * @param body Decoded JSON-RPC message body (no framing headers).
 */
void DispatchLspMessage(LspClientState &state, const std::string &body) {
    Json msg;
    if (!Json::Parse(body, &msg)) return;
    if (state.dap_mode) {
        DispatchDapMessage(state, msg);
        return;
    }
    if (msg.contains("id") && msg.contains("method")) {
        // A server-initiated *request* (e.g. DAP's runInTerminal) -- unlike
        // a plain notification, the protocol requires a reply. Previously
        // this fell into the notification branch below and got no reply at
        // all, leaving the adapter waiting forever for one (a real,
        // documented gap -- see kBuiltinDap's own comment in main.cpp).
        // Always answer, even with an empty {} result, if no handler is
        // registered -- an unanswered request is worse than a no-op one.
        const std::string &method = msg.get("method").as_string();
        Json params = msg.contains("params") ? msg.get("params") : Json::Object();
        auto it = state.request_refs.find(method);
        Json result = it != state.request_refs.end() ? state.env->CallRefWithJsonReturningJson(it->second, params)
                                                       : Json::Object();
        Json response = Json::Object();
        response["jsonrpc"] = Json("2.0");
        response["id"] = msg.get("id");
        response["result"] = result;
        SendLspRaw(state.client_id, LspFrame(response));
    } else if (msg.contains("id")) {
        int id = msg.get("id").as_int();
        auto it = state.pending.find(id);
        if (it != state.pending.end()) {
            int ref = it->second;
            state.pending.erase(it);
            state.env->CallRefWithJson(ref, msg);
            state.env->UnrefFunction(ref);
        }
    } else if (msg.contains("method")) {
        const std::string &method = msg.get("method").as_string();
        auto it = state.notification_refs.find(method);
        if (it != state.notification_refs.end()) {
            state.env->CallRefWithJson(it->second, msg.contains("params") ? msg.get("params") : Json());
        }
    }
}

// Consumes as many complete Content-Length-framed messages as `state.buffer`
// currently holds, leaving any trailing partial message buffered for the
// next chunk to complete.
/**
 * @brief Consumes as many complete Content-Length-framed messages as state.buffer currently holds, dispatching each and leaving any trailing partial message buffered for the next chunk.
 * @param state LSP client state whose raw byte buffer is parsed and drained.
 */
void PumpLspBuffer(LspClientState &state) {
    for (;;) {
        if (state.expected_len < 0) {
            size_t header_end = state.buffer.find("\r\n\r\n");
            if (header_end == std::string::npos) return;  // headers incomplete, wait for more
            size_t pos = 0;
            while (pos < header_end) {
                size_t eol = state.buffer.find("\r\n", pos);
                if (eol == std::string::npos || eol > header_end) eol = header_end;
                if (state.buffer.compare(pos, 15, "Content-Length:") == 0) {
                    state.expected_len = std::atoi(state.buffer.c_str() + pos + 15);
                }
                pos = eol + 2;
            }
            state.buffer.erase(0, header_end + 4);
            if (state.expected_len < 0) return;  // malformed: no Content-Length header seen
        }
        if (state.buffer.size() < static_cast<size_t>(state.expected_len)) return;  // body incomplete
        std::string body = state.buffer.substr(0, static_cast<size_t>(state.expected_len));
        state.buffer.erase(0, static_cast<size_t>(state.expected_len));
        state.expected_len = -1;
        DispatchLspMessage(state, body);
    }
}

// NVIM_PARITY_PLAN.md Phase 20 gap: a request pending when the server
// process/connection dies used to never fire its callback at all --
// state->pending's callback refs, and the Lua coroutines/closures waiting
// on them, just leaked/hung forever. Fires each with a synthetic JSON-RPC
// error response (same shape a real error reply would have, so callers
// already checking `.error` need no new code path) and mirrors
// l_lsp_stop's own g_lsp_clients cleanup so a later
// mep.lsp_is_running/lsp_request against this client_id correctly sees it
// as gone rather than silently queuing forever. Shared by l_lsp_start's
// on_exit (a spawned process died) and l_lsp_connect's on_exit (a TCP
// connection closed) -- from this dispatch layer's point of view they're
// the same event.
/**
 * @brief Fires every still-pending request's callback on `state` with a synthetic JSON-RPC error and removes it from g_lsp_clients.
 * @param state The client whose pending requests should be failed and which should be forgotten.
 */
void FireLspExitErrorAndCleanup(const std::shared_ptr<LspClientState> &state) {
    for (auto &kv : state->pending) {
        Json err = Json::Object();
        err["jsonrpc"] = Json("2.0");
        err["id"] = Json(kv.first);
        Json err_obj = Json::Object();
        err_obj["code"] = Json(-32000);
        err_obj["message"] = Json("LSP/DAP server exited");
        err["error"] = err_obj;
        state->env->CallRefWithJson(kv.second, err);
        state->env->UnrefFunction(kv.second);
    }
    state->pending.clear();
    if (state->client_id != 0) g_lsp_clients.erase(state->client_id);
}

/**
 * @brief Implements mep.lsp_start(argv[, opts]): spawns an LSP server process and registers it as a tracked client.
 * @param L Lua state; arg 1 is a Lua array of argv strings for the server command, optional arg 2 is an {cwd=, dap=} options table.
 * @return Number of values pushed (1: the new client id, or 0 if the spawn failed).
 */
int l_lsp_start(lua_State *L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    std::vector<std::string> argv;
    lua_Integer n = static_cast<lua_Integer>(lua_rawlen(L, 1));
    for (lua_Integer i = 1; i <= n; i++) {
        lua_rawgeti(L, 1, i);
        argv.emplace_back(luaL_checkstring(L, -1));
        lua_pop(L, 1);
    }
    std::string cwd;
    bool dap_mode = false;
    if (lua_gettop(L) >= 2 && lua_istable(L, 2)) {
        lua_getfield(L, 2, "cwd");
        if (lua_isstring(L, -1)) cwd = lua_tostring(L, -1);
        lua_pop(L, 1);
        lua_getfield(L, 2, "dap");
        dap_mode = lua_toboolean(L, -1);
        lua_pop(L, 1);
    }

    auto state = std::make_shared<LspClientState>();
    state->env = GetLuaEnv(L);
    state->dap_mode = dap_mode;
    JobManager::Callbacks cb;
    /**
     * @brief Job stdout callback: appends raw output bytes to the client's buffer and pumps out any complete LSP messages.
     * @param chunk Raw stdout bytes received from the server process.
     */
    cb.on_stdout_raw = [state](const std::string &chunk) {
        state->buffer += chunk;
        PumpLspBuffer(*state);
    };
    /**
     * @brief Job exit callback: see FireLspExitErrorAndCleanup.
     * @param (unused) The server process's exit code.
     */
    cb.on_exit = [state](int) { FireLspExitErrorAndCleanup(state); };
    int id = JobManager::Instance().Spawn(argv, cwd, std::move(cb));
    if (id != 0) {
        state->client_id = id;
        g_lsp_clients[id] = state;
    }
    lua_pushinteger(L, id);
    return 1;
}

// mep.lsp_connect(host, port) -> client_id (always in the kTcpClientIdBase+
// range; never 0). A TCP-transport sibling of mep.lsp_start for DAP
// adapters that speak JSON-RPC over a raw socket instead of stdio (R's
// vscDebugger: mep.dap_start spawns the R process itself separately via
// mep.term_start, waits for it to start listening, then calls this to
// open the actual DAP channel). The returned id works with every other
// mep.lsp_* function exactly like a mep.lsp_start id does -- g_lsp_clients/
// LspClientState/DispatchLspMessage don't know or care which transport
// backs a given client.
/**
 * @brief Implements mep.lsp_connect(host, port): opens a TCP connection and registers it as a tracked JSON-RPC client.
 * @param L Lua state; arg 1 is the host, arg 2 is the port.
 * @return Number of values pushed (1: the new client id, always in the kTcpClientIdBase+ range).
 */
int l_lsp_connect(lua_State *L) {
    const char *host = luaL_checkstring(L, 1);
    int port = static_cast<int>(luaL_checkinteger(L, 2));

    auto state = std::make_shared<LspClientState>();
    state->env = GetLuaEnv(L);
    // Its only consumer today (kBuiltinDap's R/vscDebugger path) is DAP
    // over TCP -- always DAP-shaped messages (see LspClientState::dap_mode).
    state->dap_mode = true;
    TcpJsonRpcManager::Callbacks cb;
    /**
     * @brief TCP data callback: appends raw bytes to the client's buffer and pumps out any complete LSP/DAP messages.
     * @param chunk Raw bytes received from the socket.
     */
    cb.on_data_raw = [state](const std::string &chunk) {
        state->buffer += chunk;
        PumpLspBuffer(*state);
    };
    /**
     * @brief TCP exit callback: see FireLspExitErrorAndCleanup.
     * @param (unused) Always -1 for a socket (no process exit code).
     */
    cb.on_exit = [state](int) { FireLspExitErrorAndCleanup(state); };
    int id = TcpJsonRpcManager::Instance().Connect(host, port, std::move(cb));
    state->client_id = id;
    g_lsp_clients[id] = state;
    lua_pushinteger(L, id);
    return 1;
}

// mep.lsp_request(client_id, method, params [, callback]) -> request id (or
// -1 if the client doesn't exist). `callback(message)` is invoked once
// with the full JSON-RPC response object (check `.error`/`.result`
// yourself) -- omit for a fire-and-forget request nobody needs a reply to.
/**
 * @brief Implements mep.lsp_request(client_id, method, params [, callback]): sends a JSON-RPC request to an LSP client, optionally registering a callback for its reply.
 * @param L Lua state; arg 1 is the client id, arg 2 is the method name, arg 3 is the params value (or nil), optional arg 4 is a callback function invoked with the full response.
 * @return Number of values pushed (1: the request id, or -1 if the client doesn't exist).
 */
int l_lsp_request(lua_State *L) {
    int client_id = static_cast<int>(luaL_checkinteger(L, 1));
    const char *method = luaL_checkstring(L, 2);
    Json params = (lua_gettop(L) >= 3 && !lua_isnil(L, 3)) ? LuaToJson(L, 3) : Json::Object();
    int cb_ref = 0;
    if (lua_gettop(L) >= 4 && lua_isfunction(L, 4)) {
        lua_pushvalue(L, 4);
        cb_ref = luaL_ref(L, LUA_REGISTRYINDEX);
    }
    auto it = g_lsp_clients.find(client_id);
    if (it == g_lsp_clients.end()) {
        lua_pushinteger(L, -1);
        return 1;
    }
    LspClientState &state = *it->second;
    int req_id = state.next_request_id++;
    if (cb_ref != 0) state.pending[req_id] = cb_ref;
    Json msg = Json::Object();
    if (state.dap_mode) {
        // Real DAP wire shape (see LspClientState::dap_mode) -- confirmed
        // against an actually-spawned lldb-dap: it rejects a JSON-RPC-2.0
        // {jsonrpc, id, method, params} message outright ("DAP session
        // error: missing value at (root).type").
        msg["seq"] = Json(req_id);
        msg["type"] = Json("request");
        msg["command"] = Json(method);
        msg["arguments"] = params;
    } else {
        msg["jsonrpc"] = Json("2.0");
        msg["id"] = Json(req_id);
        msg["method"] = Json(method);
        msg["params"] = params;
    }
    SendLspRaw(client_id, LspFrame(msg));
    lua_pushinteger(L, req_id);
    return 1;
}

/**
 * @brief Implements mep.lsp_notify(client_id, method, params): sends a fire-and-forget JSON-RPC notification to an LSP client.
 * @param L Lua state; arg 1 is the client id, arg 2 is the method name, arg 3 is the params value (or nil).
 * @return Number of values pushed (0).
 */
int l_lsp_notify(lua_State *L) {
    int client_id = static_cast<int>(luaL_checkinteger(L, 1));
    const char *method = luaL_checkstring(L, 2);
    Json params = (lua_gettop(L) >= 3 && !lua_isnil(L, 3)) ? LuaToJson(L, 3) : Json::Object();
    if (g_lsp_clients.find(client_id) == g_lsp_clients.end()) return 0;
    Json msg = Json::Object();
    msg["jsonrpc"] = Json("2.0");
    msg["method"] = Json(method);
    msg["params"] = params;
    SendLspRaw(client_id, LspFrame(msg));
    return 0;
}

// mep.lsp_write_pending(client_id) -> bytes: what mep has written to the
// server that the server has not read yet (its stdin pipe is full, so the
// rest waits in Job's queue rather than blocking the UI). mep.lsp_did_change
// holds the next full-text change back while this is non-zero, so a busy
// server is sent only the latest text (plans/PERFORMANCE_PLAN.md E1).
int l_lsp_write_pending(lua_State *L) {
    const int client_id = static_cast<int>(luaL_checkinteger(L, 1));
    lua_pushinteger(L, static_cast<lua_Integer>(JobManager::Instance().StdinPending(client_id)));
    return 1;
}

// mep.lsp_on_request(client_id, method, fn): like mep.lsp_on_notification,
// but for a server-initiated *request* (has both "id" and "method") --
// DAP's runInTerminal is the motivating case. fn(params) is called and
// whatever it returns (a table, or nothing) becomes the JSON-RPC
// response's `result`; DispatchLspMessage sends {} automatically if no
// handler is registered for a given method, so a request is never simply
// left unanswered.
/**
 * @brief Implements mep.lsp_on_request(client_id, method, fn): registers fn(params) to run each time the server sends a given request, replying with fn's return value; a second registration for the same method replaces the first.
 * @param L Lua state; arg 1 is the client id, arg 2 is the request method name, arg 3 is the handler function.
 * @return Number of values pushed (0).
 */
int l_lsp_on_request(lua_State *L) {
    int client_id = static_cast<int>(luaL_checkinteger(L, 1));
    const char *method = luaL_checkstring(L, 2);
    luaL_checktype(L, 3, LUA_TFUNCTION);
    auto it = g_lsp_clients.find(client_id);
    if (it == g_lsp_clients.end()) return 0;
    lua_pushvalue(L, 3);
    int ref = luaL_ref(L, LUA_REGISTRYINDEX);
    int &slot = it->second->request_refs[method];
    if (slot != 0) GetLuaEnv(L)->UnrefFunction(slot);
    slot = ref;
    return 0;
}

// mep.lsp_on_notification(client_id, method, fn): fn(params) each time the
// server sends that notification (e.g. "textDocument/publishDiagnostics").
// One handler per method per client -- registering again replaces it.
/**
 * @brief Implements mep.lsp_on_notification(client_id, method, fn): registers fn(params) to run each time the server sends a given notification; a second registration for the same method replaces the first.
 * @param L Lua state; arg 1 is the client id, arg 2 is the notification method name, arg 3 is the handler function.
 * @return Number of values pushed (0).
 */
int l_lsp_on_notification(lua_State *L) {
    int client_id = static_cast<int>(luaL_checkinteger(L, 1));
    const char *method = luaL_checkstring(L, 2);
    luaL_checktype(L, 3, LUA_TFUNCTION);
    auto it = g_lsp_clients.find(client_id);
    if (it == g_lsp_clients.end()) return 0;
    lua_pushvalue(L, 3);
    int ref = luaL_ref(L, LUA_REGISTRYINDEX);
    int &slot = it->second->notification_refs[method];
    if (slot != 0) GetLuaEnv(L)->UnrefFunction(slot);
    slot = ref;
    return 0;
}

/**
 * @brief Implements mep.lsp_stop(client_id): kills an LSP server process and removes its tracked client state.
 * @param L Lua state; arg 1 is the client id to stop.
 * @return Number of values pushed (0).
 */
int l_lsp_stop(lua_State *L) {
    int client_id = static_cast<int>(luaL_checkinteger(L, 1));
    if (client_id >= kTcpClientIdBase) {
        TcpJsonRpcManager::Instance().Close(client_id);
    } else {
        JobManager::Instance().Kill(client_id);
    }
    g_lsp_clients.erase(client_id);
    return 0;
}

/**
 * @brief Implements mep.lsp_is_running(client_id): checks whether an LSP client's server process/connection is still running.
 * @param L Lua state; arg 1 is the client id to check.
 * @return Number of values pushed (1: boolean, whether the process/connection is running).
 */
int l_lsp_is_running(lua_State *L) {
    int client_id = static_cast<int>(luaL_checkinteger(L, 1));
    bool running = client_id >= kTcpClientIdBase ? TcpJsonRpcManager::Instance().IsRunning(client_id)
                                                  : JobManager::Instance().IsRunning(client_id);
    lua_pushboolean(L, running);
    return 1;
}

// mep.set_completion_source(fn): fn(prefix) -> array of candidate words
// (Phase 22).
/**
 * @brief Implements mep.set_completion_source(fn): registers fn(prefix) -> array of candidate words as the buffer's completion source.
 * @param L Lua state; arg 1 is the completion-source function.
 * @return Number of values pushed (0).
 */
int l_set_completion_source(lua_State *L) {
    luaL_checktype(L, 1, LUA_TFUNCTION);
    lua_pushvalue(L, 1);
    int ref = luaL_ref(L, LUA_REGISTRYINDEX);
    GetEditor(L)->SetCompletionSourceRef(ref);
    return 0;
}

// mep.set_completion_accept_hook(fn): see SetCompletionAcceptHookRef's
// comment (editor.h) -- Phase 23's LSP insertTextFormat=Snippet wiring.
/**
 * @brief Implements mep.set_completion_accept_hook(fn): registers fn as the hook invoked when a completion item is accepted (used for LSP insertTextFormat=Snippet expansion).
 * @param L Lua state; arg 1 is the accept-hook function.
 * @return Number of values pushed (0).
 */
int l_set_completion_accept_hook(lua_State *L) {
    luaL_checktype(L, 1, LUA_TFUNCTION);
    lua_pushvalue(L, 1);
    int ref = luaL_ref(L, LUA_REGISTRYINDEX);
    GetEditor(L)->SetCompletionAcceptHookRef(ref);
    return 0;
}

// mep.set_completion_resolve_hook(fn): see SetCompletionResolveHookRef's
// comment (editor.h) -- Phase 22 follow-up's completionItem/resolve gap.
int l_set_completion_resolve_hook(lua_State *L) {
    luaL_checktype(L, 1, LUA_TFUNCTION);
    lua_pushvalue(L, 1);
    int ref = luaL_ref(L, LUA_REGISTRYINDEX);
    GetEditor(L)->SetCompletionResolveHookRef(ref);
    return 0;
}

// --- Inline suggestion / "ghost text" (kBuiltinCopilot) ---------------
// See SetInlineSuggestion's comment (editor.h). These are the whole
// C++ surface the Copilot module needs: everything protocol-shaped
// (which server, which request, what the response means) stays in Lua.

// mep.set_inline_suggestion(text [, row, col]): show `text` dimmed at the
// cursor, as if it were already typed. row/col (1-based row, 1-based col,
// matching mep.cursor()) anchor it; omitted, the current cursor is used.
// An empty/absent text clears it.
int l_set_inline_suggestion(lua_State *L) {
    size_t len = 0;
    const char *text = lua_isnoneornil(L, 1) ? "" : luaL_checklstring(L, 1, &len);
    Editor *ed = GetEditor(L);
    int row0 = 0, col0 = 0;
    ed->GetCursorForLua(&row0, &col0);
    int row = row0 + 1, col = col0 + 1;
    if (lua_isnumber(L, 2)) row = static_cast<int>(lua_tointeger(L, 2));
    if (lua_isnumber(L, 3)) col = static_cast<int>(lua_tointeger(L, 3));
    ed->SetInlineSuggestion(std::string(text, len), row - 1, col - 1);
    return 0;
}

// mep.clear_inline_suggestion().
int l_clear_inline_suggestion(lua_State *L) {
    GetEditor(L)->ClearInlineSuggestion();
    return 0;
}

// mep.inline_suggestion() -> text, visible. `text` is whatever is left of
// the suggestion (a partial accept or typing through it trims the front),
// "" if there is none; `visible` is false while it's anchored somewhere
// the cursor no longer is.
int l_inline_suggestion(lua_State *L) {
    Editor *ed = GetEditor(L);
    const std::string &text = ed->InlineSuggestionText();
    lua_pushlstring(L, text.data(), text.size());
    lua_pushboolean(L, ed->InlineSuggestionVisible());
    return 2;
}

// mep.accept_inline_suggestion([what]) -> bool. `what` is 'all' (default),
// 'word' or 'line'. Exposed for user mappings; the built-in Tab/Alt-Right
// keys go straight to the same Editor methods (HandleInsertInput).
int l_accept_inline_suggestion(lua_State *L) {
    const char *what = luaL_optstring(L, 1, "all");
    Editor *ed = GetEditor(L);
    bool ok = false;
    if (std::string(what) == "word") {
        ok = ed->AcceptInlineSuggestionPartial(/*whole_line=*/false) > 0;
    } else if (std::string(what) == "line") {
        ok = ed->AcceptInlineSuggestionPartial(/*whole_line=*/true) > 0;
    } else {
        ok = ed->AcceptInlineSuggestion();
    }
    lua_pushboolean(L, ok);
    return 1;
}

// mep.set_inline_suggestion_accept_hook(fn): fn(accepted_length) -- 0 for a
// full accept, the UTF-16 prefix length for a partial one. See
// SetInlineSuggestionAcceptHookRef's comment (editor.h).
int l_set_inline_suggestion_accept_hook(lua_State *L) {
    luaL_checktype(L, 1, LUA_TFUNCTION);
    lua_pushvalue(L, 1);
    int ref = luaL_ref(L, LUA_REGISTRYINDEX);
    GetEditor(L)->SetInlineSuggestionAcceptHookRef(ref);
    return 0;
}

// mep.set_insert_tab_hook(fn): fn(shift) -> bool. Phase 23's Tab/Shift-Tab
// tabstop cycling -- see SetInsertTabHookRef's comment (editor.h).
int l_set_insert_tab_hook(lua_State *L) {
    luaL_checktype(L, 1, LUA_TFUNCTION);
    lua_pushvalue(L, 1);
    int ref = luaL_ref(L, LUA_REGISTRYINDEX);
    GetEditor(L)->SetInsertTabHookRef(ref);
    return 0;
}

// mep.set_on_directory_open(fn): fn(path). Editor::LoadFile calls this
// whenever ":e"/"mep.open" is asked to open a path that's a directory --
// see SetDirectoryOpenHookRef's own comment (editor.h). kBuiltinFileTree's
// mep.tree_open_in_pane is the intended (and, so far, only) registrant.
int l_set_on_directory_open(lua_State *L) {
    luaL_checktype(L, 1, LUA_TFUNCTION);
    lua_pushvalue(L, 1);
    int ref = luaL_ref(L, LUA_REGISTRYINDEX);
    GetEditor(L)->SetDirectoryOpenHookRef(ref);
    return 0;
}

int l_filename(lua_State *L) {
    lua_pushstring(L, GetEditor(L)->CurrentBuffer().filename.c_str());
    return 1;
}

// mep.set_on_quit_unsaved(fn): fn(scope) where scope is "all" (:qa/:wqa) or
// "current" (:q). Editor::QuitAll/QuitCurrent call this instead of printing
// E37 when they hit unsaved buffers -- kBuiltinPickerSources' save/discard
// popup is the intended registrant.
int l_set_on_quit_unsaved(lua_State *L) {
    luaL_checktype(L, 1, LUA_TFUNCTION);
    lua_pushvalue(L, 1);
    int ref = luaL_ref(L, LUA_REGISTRYINDEX);
    GetEditor(L)->SetQuitUnsavedHookRef(ref);
    return 0;
}

// mep.unsaved_buffers() -> array of {id=, name=}: every buffer with unsaved
// changes a normal save could clear (Editor::IsUnsavedForQuit). Same skip
// set as the :qa guard, so the popup and the guard never disagree.
int l_unsaved_buffers(lua_State *L) {
    std::vector<std::pair<int, std::string>> list = GetEditor(L)->UnsavedBufferList();
    lua_createtable(L, static_cast<int>(list.size()), 0);
    for (size_t i = 0; i < list.size(); i++) {
        lua_createtable(L, 0, 2);
        lua_pushinteger(L, list[i].first);
        lua_setfield(L, -2, "id");
        lua_pushstring(L, list[i].second.c_str());
        lua_setfield(L, -2, "name");
        lua_rawseti(L, -2, static_cast<int>(i) + 1);
    }
    return 1;
}

// mep.buffer_save(id [, force]) -> bool: writes buffer `id` to its own
// filename. false (with an E32/E141/E13 status) on an unnamed buffer, a
// write error, or a file that changed on disk under the buffer. `force`
// overrides only that last case (SaveBuffer's staleness guard) -- the quit
// popup passes it after telling the user the file changed and being told to
// overwrite anyway.
int l_buffer_save(lua_State *L) {
    int id = static_cast<int>(luaL_checkinteger(L, 1));
    const bool force = lua_toboolean(L, 2) != 0;
    lua_pushboolean(L, GetEditor(L)->SaveBufferById(id, force) ? 1 : 0);
    return 1;
}

// mep.buffer_changed_on_disk(id) -> bool: whether `id`'s file was rewritten
// under it since it was read or last written (a `git pull`, a rebase,
// another editor). False whenever that can't be known -- see
// Editor::BufferChangedOnDisk.
int l_buffer_changed_on_disk(lua_State *L) {
    int id = static_cast<int>(luaL_checkinteger(L, 1));
    lua_pushboolean(L, GetEditor(L)->BufferChangedOnDisk(id) ? 1 : 0);
    return 1;
}

// mep.buffer_reload(id [, force]) -> bool: re-reads `id`'s file from disk in
// place, keeping each pane's clamped cursor and the buffer's folds/marks.
// Without `force` a buffer with unsaved edits is left alone (false); with it
// the edits go to the undo stack, so `u` brings them back.
int l_buffer_reload(lua_State *L) {
    int id = static_cast<int>(luaL_checkinteger(L, 1));
    const bool force = lua_toboolean(L, 2) != 0;
    lua_pushboolean(L, GetEditor(L)->ReloadBufferFromDisk(id, force) ? 1 : 0);
    return 1;
}

// mep.reload_changed_buffers([root]) -> reloaded_count, conflicts
// Re-reads every unmodified buffer under `root` whose file changed on disk;
// `conflicts` is an array of display names of the buffers that changed on
// disk but hold unsaved edits, so were deliberately left alone. What the git
// integration calls after any command that rewrites the working tree -- mep
// watches no files, so that moment is the only notification there is.
int l_reload_changed_buffers(lua_State *L) {
    const std::string root = luaL_optstring(L, 1, "");
    std::vector<std::string> conflicts;
    const int reloaded = GetEditor(L)->ReloadChangedBuffersUnder(root, &conflicts);
    lua_pushinteger(L, reloaded);
    lua_createtable(L, static_cast<int>(conflicts.size()), 0);
    for (size_t i = 0; i < conflicts.size(); i++) {
        lua_pushlstring(L, conflicts[i].data(), conflicts[i].size());
        lua_rawseti(L, -2, static_cast<int>(i) + 1);
    }
    return 2;
}

// mep.read_disk_lines(path) -> array of lines, or nil. Always reads the file
// on disk, even when it's open as a buffer with unsaved edits (unlike
// mep.read_lines). The save/discard popup diffs against this.
int l_read_disk_lines(lua_State *L) {
    const char *path = luaL_checkstring(L, 1);
    std::vector<std::string> lines;
    if (!GetEditor(L)->ReadDiskLines(path, &lines)) {
        lua_pushnil(L);
        return 1;
    }
    lua_createtable(L, static_cast<int>(lines.size()), 0);
    for (size_t i = 0; i < lines.size(); i++) {
        lua_pushlstring(L, lines[i].data(), lines[i].size());
        lua_rawseti(L, -2, static_cast<int>(i) + 1);
    }
    return 1;
}

// --- The browser pane's networking surface ---------------------------------
// mep.http_get(url [, timeout_ms]) -> {ok=, status=, status_text=, url=,
// content_type=, body=, error=}: a blocking GET (http_client.h). What
// :Browse uses to load a page from a URL -- plain sockets for http://
// (so a page served from localhost needs nothing but mep), curl for
// https://. `ok` is "a response arrived", whatever its status.
/**
 * @brief Implements mep.http_get(url, timeout_ms): performs a blocking HTTP GET.
 * @param L Lua state; arg 1 the URL, optional arg 2 the timeout in milliseconds (default 10000).
 * @return Number of values pushed (1: the response table).
 */
int l_http_get(lua_State *L) {
    const char *url = luaL_checkstring(L, 1);
    const int timeout_ms = static_cast<int>(luaL_optinteger(L, 2, 10000));
    HttpResponse response = HttpGet(url, timeout_ms);
    lua_createtable(L, 0, 7);
    lua_pushboolean(L, response.ok);
    lua_setfield(L, -2, "ok");
    lua_pushinteger(L, response.status);
    lua_setfield(L, -2, "status");
    lua_pushlstring(L, response.status_text.data(), response.status_text.size());
    lua_setfield(L, -2, "status_text");
    lua_pushlstring(L, response.url.data(), response.url.size());
    lua_setfield(L, -2, "url");
    const std::string content_type = response.ContentType();
    lua_pushlstring(L, content_type.data(), content_type.size());
    lua_setfield(L, -2, "content_type");
    lua_pushlstring(L, response.body.data(), response.body.size());
    lua_setfield(L, -2, "body");
    lua_pushlstring(L, response.error.data(), response.error.size());
    lua_setfield(L, -2, "error");
    return 1;
}

namespace {
// Every static server this process has started (mep.http_serve). Process
// lifetime: a server keeps running until mep.http_stop or exit, whatever
// buffer/workspace is active -- it serves files, it doesn't belong to a pane.
std::vector<std::unique_ptr<HttpStaticServer>> &HttpServers() {
    static std::vector<std::unique_ptr<HttpStaticServer>> servers;
    return servers;
}
}  // namespace

// mep.http_serve(dir [, port]) -> port | nil, err: serves `dir` on
// 127.0.0.1 (http_server.h). Port 0/omitted lets the OS pick a free one;
// asking again for a directory that is already being served returns that
// server's port instead of starting a second one.
/**
 * @brief Implements mep.http_serve(dir, port): starts an in-process static file server on 127.0.0.1.
 * @param L Lua state; arg 1 the directory, optional arg 2 the port (0 = any free port).
 * @return Number of values pushed (1: the bound port; or 2: nil and an error message).
 */
int l_http_serve(lua_State *L) {
    const char *dir = luaL_checkstring(L, 1);
    const int port = static_cast<int>(luaL_optinteger(L, 2, 0));
    std::error_code ec;
    const std::string canonical = std::filesystem::weakly_canonical(std::filesystem::path(dir), ec).string();
    for (const auto &server : HttpServers()) {
        if (server->Running() && server->Root() == canonical && (port == 0 || port == server->Port())) {
            lua_pushinteger(L, server->Port());
            return 1;
        }
    }
    auto server = std::make_unique<HttpStaticServer>();
    std::string error;
    if (!server->Start(dir, port, &error)) {
        lua_pushnil(L);
        lua_pushlstring(L, error.data(), error.size());
        return 2;
    }
    lua_pushinteger(L, server->Port());
    HttpServers().push_back(std::move(server));
    return 1;
}

/**
 * @brief Implements mep.http_stop(port): stops the server on `port`, or every server when omitted/0.
 * @param L Lua state; optional arg 1 the port.
 * @return Number of values pushed (1: how many servers were stopped).
 */
int l_http_stop(lua_State *L) {
    const int port = static_cast<int>(luaL_optinteger(L, 1, 0));
    auto &servers = HttpServers();
    int stopped = 0;
    for (auto it = servers.begin(); it != servers.end();) {
        if (port == 0 || (*it)->Port() == port) {
            (*it)->Stop();
            it = servers.erase(it);
            stopped++;
        } else {
            ++it;
        }
    }
    lua_pushinteger(L, stopped);
    return 1;
}

/**
 * @brief Implements mep.http_servers(): lists the running static servers.
 * @param L Lua state.
 * @return Number of values pushed (1: array of {port=, root=, requests=}).
 */
int l_http_servers(lua_State *L) {
    const auto &servers = HttpServers();
    lua_createtable(L, static_cast<int>(servers.size()), 0);
    int index = 1;
    for (const auto &server : servers) {
        if (!server->Running()) continue;
        lua_createtable(L, 0, 3);
        lua_pushinteger(L, server->Port());
        lua_setfield(L, -2, "port");
        lua_pushlstring(L, server->Root().data(), server->Root().size());
        lua_setfield(L, -2, "root");
        lua_pushinteger(L, static_cast<lua_Integer>(server->RequestCount()));
        lua_setfield(L, -2, "requests");
        lua_rawseti(L, -2, index++);
    }
    return 1;
}

// mep.url_normalize(text) -> what the omnibar would load for `text`
// (urlutil::NormalizeOmnibarInput): "localhost:8000" -> "http://localhost:8000",
// ":8080/x" -> "http://localhost:8080/x", "example.com" -> "https://example.com";
// a URL with a scheme or a local path comes back unchanged.
/**
 * @brief Implements mep.url_normalize(text): normalizes omnibar input into a loadable target.
 * @param L Lua state; arg 1 the typed text.
 * @return Number of values pushed (1: the normalized target).
 */
// mep.browser_open(target): a WebKit web view in the current pane
// (Editor::OpenBrowserInPlace, :Browser). `target` as the address bar
// takes it; "" or nil opens a blank page with the address bar ready.
// Returns true, or false plus why where there is no WebKit view to open.
int l_browser_open(lua_State *L) {
    std::string why;
    const bool ok = GetEditor(L)->OpenBrowserInPlace(luaL_optstring(L, 1, ""), &why);
    lua_pushboolean(L, ok);
    if (ok) return 1;
    lua_pushstring(L, why.c_str());
    return 2;
}

// mep.browser(action [, arg]): acts on the current pane's web view --
// "back", "forward", "reload", "address", "go" (to `arg`), "theme" (`arg`
// "on", "off" or "" to toggle mep's colours on the page). False when the
// current pane is not a :Browser pane.
int l_browser(lua_State *L) {
    lua_pushboolean(L, GetEditor(L)->BrowserAction(luaL_checkstring(L, 1), luaL_optstring(L, 2, "")));
    return 1;
}

// mep.browser_url(): the current :Browser pane's URL, nil elsewhere.
int l_browser_url(lua_State *L) {
    std::string url;
    if (!GetEditor(L)->BrowserUrl(&url)) {
        lua_pushnil(L);
        return 1;
    }
    lua_pushstring(L, url.c_str());
    return 1;
}

int l_url_normalize(lua_State *L) {
    const std::string out = urlutil::NormalizeOmnibarInput(luaL_checkstring(L, 1));
    lua_pushlstring(L, out.data(), out.size());
    return 1;
}

/**
 * @brief Implements mep.url_resolve(base, ref): resolves a reference against an absolute URL.
 * @param L Lua state; arg 1 the base URL, arg 2 the reference.
 * @return Number of values pushed (1: the absolute URL).
 */
int l_url_resolve(lua_State *L) {
    const std::string out = urlutil::ResolveUrl(luaL_checkstring(L, 1), luaL_checkstring(L, 2));
    lua_pushlstring(L, out.data(), out.size());
    return 1;
}

/**
 * @brief Implements mep.html_settle([timeout_ms]): runs the focused html pane's page (timers, promises, animation frames) until it goes idle or the budget is spent.
 * @param L Lua state; optional arg 1 is the wall-clock budget in ms (default 3000).
 * @return 1 (pushes whether the page went idle within the budget).
 */
int l_html_settle(lua_State *L) {
    Editor *e = GetEditor(L);
    const int budget = static_cast<int>(luaL_optinteger(L, 1, 3000));
    lua_pushboolean(L, e->SettleHtmlScripts(e->CurrentBufferId(), budget));
    return 1;
}

/**
 * @brief Implements mep.html_title(): the focused html pane's document title (what a page's script last set).
 * @param L Lua state.
 * @return Number of values pushed (1: the title, or nil when the focused buffer isn't an html pane).
 */
int l_html_title(lua_State *L) {
    Editor *ed = GetEditor(L);
    const int buffer_id = ed->CurrentBufferId();
    if (!ed->IsHtmlBuffer(buffer_id)) {
        lua_pushnil(L);
        return 1;
    }
    const std::string title = ed->HtmlTitle(buffer_id);
    lua_pushlstring(L, title.data(), title.size());
    return 1;
}

// mep.html_source_lines([buf]) -> {scroll =, view_h =, lines = {{line =,
// line_end =, y =, h =}, ...}} | nil: a mepml export's source-line tags
// (data-line) in html pane `buf` (default: the current buffer) -- each
// tagged element's 1-based source lines and where it was last laid out,
// in page px like `scroll` (the pane's scroll offset) and `view_h` (its
// visible height). Sorted by line. nil when `buf` isn't an html pane.
/**
 * @brief Implements mep.html_source_lines([buf]): an html pane's mepml source-line tags with their laid-out positions, plus its scroll offset and visible height.
 * @param L Lua state; optional arg 1 is the html buffer id (default: the current buffer).
 * @return Number of values pushed (1: the table, or nil when the buffer isn't an html pane).
 */
int l_html_source_lines(lua_State *L) {
    Editor *ed = GetEditor(L);
    const int buffer_id = static_cast<int>(luaL_optinteger(L, 1, ed->CurrentBufferId()));
    const HtmlSession *sess = ed->GetHtml(buffer_id);
    if (!sess) {
        lua_pushnil(L);
        return 1;
    }
    lua_newtable(L);
    lua_pushnumber(L, static_cast<lua_Number>(sess->scroll_y));
    lua_setfield(L, -2, "scroll");
    lua_pushnumber(L, static_cast<lua_Number>(sess->doc.view_h > 0.0f ? sess->doc.view_h : static_cast<float>(sess->viewport_h)));
    lua_setfield(L, -2, "view_h");
    lua_newtable(L);
    int n = 0;
    for (const Editor::HtmlSourceLine &s : ed->HtmlSourceLines(buffer_id)) {
        lua_newtable(L);
        lua_pushinteger(L, s.line);
        lua_setfield(L, -2, "line");
        lua_pushinteger(L, s.line_end);
        lua_setfield(L, -2, "line_end");
        lua_pushnumber(L, static_cast<lua_Number>(s.y));
        lua_setfield(L, -2, "y");
        lua_pushnumber(L, static_cast<lua_Number>(s.h));
        lua_setfield(L, -2, "h");
        lua_rawseti(L, -2, ++n);
    }
    lua_setfield(L, -2, "lines");
    return 1;
}

// mep.html_scroll_to(buf, y): scrolls html pane `buf` to page-space scroll
// offset `y` (the units mep.html_source_lines reports), clamped to the page.
/**
 * @brief Implements mep.html_scroll_to(buf, y): scrolls an html pane straight to a page-space offset.
 * @param L Lua state; arg 1 is the html buffer id, arg 2 the target scroll offset in page px.
 * @return Number of values pushed (0).
 */
int l_html_scroll_to(lua_State *L) {
    GetEditor(L)->ScrollHtmlTo(static_cast<int>(luaL_checkinteger(L, 1)), static_cast<float>(luaL_checknumber(L, 2)));
    return 0;
}

/**
 * @brief Implements mep.html_omnibar_edit(): puts the focused html pane's omnibar into edit mode.
 * @param L Lua state.
 * @return Number of values pushed (0).
 */
int l_html_omnibar_edit(lua_State *L) {
    Editor *ed = GetEditor(L);
    ed->BeginHtmlOmnibarEdit(ed->CurrentBufferId());
    return 0;
}

// mep.html_open(path [, origin]): opens `path` (a real local .html file's
// path -- see html_doc.h) as a rendered HtmlSession preview pane in the
// current pane, parsing+running its scripts (Editor::OpenHtmlInPlace).
// Deliberately not reachable from :e's own LoadFile dispatch (see
// Mode::Html's own comment in editor.h) -- mep.browse_command's in-pane
// default (kBuiltinTextTools, main.cpp) is the only intended caller; a
// remote URL goes through that same function too, but only after
// mep.browse_command has already fetched it to a local temp file via
// curl, since this function itself never does any network I/O. `origin`
// (HtmlSession::origin) is the user-facing URL/path to remember for
// reload/the address bar -- defaults to `path` itself, correct for a
// plain local-file open; mep.browse_open_in_pane passes the real URL
// explicitly for its own curl-fetched-tempfile case.
int l_html_open(lua_State *L) {
    const char *path = luaL_checkstring(L, 1);
    const char *origin = luaL_optstring(L, 2, path);
#if !defined(__EMSCRIPTEN__)
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        GetEditor(L)->Notify("Can't open \"" + std::string(path) + "\"", Editor::NotifyLevel::Error);
        return 0;
    }
    std::vector<unsigned char> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    // Absolute-ized (rather than stored as whatever relative/absolute
    // string the caller passed) so a <img src="relative/path"> inside the
    // page can be resolved against this file's own directory regardless of
    // what mep's cwd is by the time DrawPane's HTML branch (main.cpp) lays
    // that out -- cwd can change (mep.fs_chdir) any time after this open
    // call, well before the next frame's own layout pass runs.
    std::error_code abs_ec;
    std::filesystem::path abs_path = std::filesystem::absolute(path, abs_ec);
    std::string source = abs_ec ? path : abs_path.string();
    GetEditor(L)->OpenHtmlInPlace(origin, source, bytes.data(), bytes.size());
#else
    // The wasm sandbox has no local filesystem of its own to read a
    // fetched/local html file from outside the bridge (see serve.ts's own
    // header) -- out of scope for the same reason mep.browse's external
    // WebKitGTK window already is on that build.
    GetEditor(L)->Notify("mep.html_open: not supported in the wasm build", Editor::NotifyLevel::Error);
#endif
    return 0;
}

// mep.html_current_origin(): the current pane's HtmlSession::origin, or
// nil if the current pane isn't an HTML pane -- lets mep.browse_reload/
// mep.browse_open_bar (kBuiltinTextTools) know what to re-fetch/prefill
// without a numeric buffer-id round-trip through Lua (both this and
// mep.html_reload below always act on "whatever pane is current", the
// same implicit-current-buffer convention mep.filename()/mep.line_count()
// already use throughout).
int l_html_current_origin(lua_State *L) {
    const Editor *ed = GetEditor(L);
    const HtmlSession *sess = ed->GetHtml(ed->CurrentBufferId());
    if (!sess) {
        lua_pushnil(L);
        return 1;
    }
    lua_pushlstring(L, sess->origin.data(), sess->origin.size());
    return 1;
}

// mep.html_reload(path [, origin]): re-reads local file `path` and
// re-parses it INTO the current pane's existing HtmlSession in place
// (Editor::ReloadHtmlBuffer) -- unlike mep.html_open, never creates a new
// buffer/session or does a dedup-by-source lookup; a hard overwrite of
// whichever HTML pane is currently active. `origin` defaults to `path`,
// same convention as mep.html_open. A no-op (with a notification) if the
// current pane isn't an HTML pane, or if `path` can't be read.
int l_html_reload(lua_State *L) {
    const char *path = luaL_checkstring(L, 1);
    const char *origin = luaL_optstring(L, 2, path);
#if !defined(__EMSCRIPTEN__)
    Editor *ed = GetEditor(L);
    int buffer_id = ed->CurrentBufferId();
    if (!ed->GetHtml(buffer_id)) {
        ed->Notify("Not an HTML pane", Editor::NotifyLevel::Warn);
        return 0;
    }
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        ed->Notify("Can't open \"" + std::string(path) + "\"", Editor::NotifyLevel::Error);
        return 0;
    }
    std::vector<unsigned char> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    ed->ReloadHtmlBuffer(buffer_id, origin, path, bytes.data(), bytes.size());
#else
    GetEditor(L)->Notify("mep.html_reload: not supported in the wasm build", Editor::NotifyLevel::Error);
#endif
    return 0;
}

// mep.html_navigate(path [, origin]) is html_reload's history-recording
// counterpart, used by the in-pane browser for links and the address bar.
int l_html_navigate(lua_State *L) {
    const char *path = luaL_checkstring(L, 1);
    const char *origin = luaL_optstring(L, 2, path);
#if !defined(__EMSCRIPTEN__)
    Editor *ed = GetEditor(L);
    int buffer_id = ed->CurrentBufferId();
    if (!ed->GetHtml(buffer_id)) {
        ed->Notify("Not an HTML pane", Editor::NotifyLevel::Warn);
        return 0;
    }
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        ed->Notify("Can't open \"" + std::string(path) + "\"", Editor::NotifyLevel::Error);
        return 0;
    }
    std::vector<unsigned char> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    std::error_code abs_ec;
    std::filesystem::path abs_path = std::filesystem::absolute(path, abs_ec);
    std::string source = abs_ec ? path : abs_path.string();
    ed->NavigateHtmlBuffer(buffer_id, origin, source, bytes.data(), bytes.size());
#else
    GetEditor(L)->Notify("mep.html_navigate: not supported in the wasm build", Editor::NotifyLevel::Error);
#endif
    return 0;
}

// mep.pdf_reload(path): re-reads local file `path` and re-decodes it INTO
// the current pane's existing PdfSession in place (Editor::ReloadPdfBuffer)
// -- same "hard overwrite of whichever <type> pane is currently active,
// used to refresh an already-recompiled output file" role mep.html_reload
// plays for HTML (kBuiltinRunButton's org branch, main.cpp, is the
// intended caller for both). A no-op (with a notification) if the current
// pane isn't a PDF pane, or if `path` can't be read.
int l_pdf_reload(lua_State *L) {
    const char *path = luaL_checkstring(L, 1);
#if !defined(__EMSCRIPTEN__)
    Editor *ed = GetEditor(L);
    int buffer_id = ed->CurrentBufferId();
    if (!ed->IsPdfBuffer(buffer_id)) {
        ed->Notify("Not a PDF pane", Editor::NotifyLevel::Warn);
        return 0;
    }
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        ed->Notify("Can't open \"" + std::string(path) + "\"", Editor::NotifyLevel::Error);
        return 0;
    }
    std::vector<unsigned char> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    ed->ReloadPdfBuffer(buffer_id, bytes.data(), bytes.size());
#else
    GetEditor(L)->Notify("mep.pdf_reload: not supported in the wasm build", Editor::NotifyLevel::Error);
#endif
    return 0;
}

// mep.is_pdf_buffer(buffer_id) -> bool: whether `buffer_id` is a PDF
// pane -- lets Lua-side dispatch (the Structure sidebar, kBuiltinStructure)
// distinguish a PDF buffer from a normal text one by something other
// than sniffing the ".pdf" file extension.
int l_is_pdf_buffer(lua_State *L) {
    int buffer_id = static_cast<int>(luaL_checkinteger(L, 1));
    lua_pushboolean(L, GetEditor(L)->IsPdfBuffer(buffer_id));
    return 1;
}

// mep.pdf_outline(buffer_id) -> array of {title, page, depth}, or nil if
// buffer_id isn't a PDF pane or its document has no /Outlines dict at
// all (most PDFs don't). `page` is 1-indexed (matching mep.get_line's/
// TSStructureNode's own row convention throughout this codebase) with 0
// used as the "unresolved" sentinel -- PdfDoc::Outline's own -1 (a named
// destination this engine doesn't resolve, pdf_outline.h) shifted by the
// same +1 every real page index gets, landing on 0, which (unlike -1)
// is never a legitimate 1-indexed page number, so Lua-side code can
// just check `item.page == 0` rather than needing a second "resolved"
// boolean field.
int l_pdf_outline(lua_State *L) {
    int buffer_id = static_cast<int>(luaL_checkinteger(L, 1));
    const PdfBufferState *bs = GetEditor(L)->PdfBufferFor(buffer_id);
    if (!bs || !bs->doc) {
        lua_pushnil(L);
        return 1;
    }
    std::vector<PdfOutlineItem> items = bs->doc->Outline();
    if (items.empty()) {
        lua_pushnil(L);
        return 1;
    }
    lua_newtable(L);
    for (size_t i = 0; i < items.size(); ++i) {
        lua_newtable(L);
        lua_pushstring(L, items[i].title.c_str());
        lua_setfield(L, -2, "title");
        lua_pushinteger(L, items[i].page + 1);
        lua_setfield(L, -2, "page");
        lua_pushinteger(L, items[i].depth);
        lua_setfield(L, -2, "depth");
        lua_rawseti(L, -2, static_cast<int>(i) + 1);
    }
    return 1;
}

// mep.pdf_goto_page(buffer_id, page): jumps buffer_id's own PDF viewer
// to `page` (1-indexed, clamped to the valid range) -- a no-op if
// buffer_id isn't a PDF pane. Built for the Structure sidebar's PDF-
// outline click-to-jump (kBuiltinStructure, main.cpp), which has no
// text row/col to hand mep.set_cursor the way every other filetype's
// structure entries do.
int l_pdf_goto_page(lua_State *L) {
    int buffer_id = static_cast<int>(luaL_checkinteger(L, 1));
    int page = static_cast<int>(luaL_checkinteger(L, 2)) - 1;
    GetEditor(L)->GotoPdfPage(buffer_id, page);
    return 0;
}

namespace {
// One `/` result as the picker lists it: {context=, col_start=, col_end=}
// (the match's span in context, 1-based, end exclusive), plus page= for a PDF.
void PushFindResult(lua_State *L, const std::string &context, int hl_start, int hl_end, int page) {
    lua_createtable(L, 0, 4);
    lua_pushlstring(L, context.data(), context.size());
    lua_setfield(L, -2, "context");
    lua_pushinteger(L, hl_start + 1);
    lua_setfield(L, -2, "col_start");
    lua_pushinteger(L, hl_end + 1);
    lua_setfield(L, -2, "col_end");
    if (page > 0) {
        lua_pushinteger(L, page);
        lua_setfield(L, -2, "page");
    }
}

int BufferArg(lua_State *L, int idx) {
    return lua_isnoneornil(L, idx) ? GetEditor(L)->CurrentBufferId() : static_cast<int>(luaL_checkinteger(L, idx));
}

// A 1-based match index argument as 0-based; -1 for nil.
int MatchIndexArg(lua_State *L, int idx) {
    return lua_isnoneornil(L, idx) ? -1 : static_cast<int>(luaL_checkinteger(L, idx)) - 1;
}
}  // namespace

// mep.html_find(buffer_id, query) -> occurrences of query on the html page as {context=, col_start=, col_end=}, and the total count
// -- top to bottom (the first 2000), case-insensitive, a phrase free to wrap onto the next
// line; context is the text around it and col_start/col_end the match's
// span in it (1-based, end exclusive). nil if buffer_id isn't an html page.
// Reads the text the last `/` collected (mep.html_search).
int l_html_find(lua_State *L) {
    const std::vector<HtmlMatch> *matches = GetEditor(L)->HtmlFind(BufferArg(L, 1), luaL_checkstring(L, 2));
    if (!matches) {
        lua_pushnil(L);
        return 1;
    }
    const size_t shown = std::min(matches->size(), kFindResultLimit);
    lua_createtable(L, static_cast<int>(shown), 0);
    for (size_t i = 0; i < shown; ++i) {
        const HtmlMatch &m = (*matches)[i];
        PushFindResult(L, m.context, m.hl_start, m.hl_end, 0);
        lua_rawseti(L, -2, static_cast<int>(i) + 1);
    }
    lua_pushinteger(L, static_cast<lua_Integer>(matches->size()));
    return 2;
}

// mep.html_preview_match(buffer_id, index): previews result `index` of the last mep.html_find, rendered, in the picker
// (on the page, the match marked); nil clears the preview.
int l_html_preview_match(lua_State *L) {
    GetEditor(L)->SetPickerDocPreview(Editor::PickerDocPreview::kHtml, BufferArg(L, 1), MatchIndexArg(L, 2));
    return 0;
}

// mep.html_goto_match(buffer_id, index): scrolls to result `index` of the last mep.html_find and highlights them all
// -- n/p in the page then step through them, Esc clears them.
int l_html_goto_match(lua_State *L) {
    GetEditor(L)->HtmlGotoMatch(BufferArg(L, 1), MatchIndexArg(L, 2));
    return 0;
}

// mep.html_search([buffer_id]): opens the `/` find-in-page picker over an html page
// (default: the current buffer) -- on the next frame, once the pane has
// been laid out (Editor::RequestHtmlLines).
int l_html_search(lua_State *L) {
    GetEditor(L)->RequestHtmlLines(BufferArg(L, 1));
    return 0;
}

// mep.pdf_find(buffer_id, query) -> occurrences of query in the PDF as {page=, context=, col_start=, col_end=}, and the total count
// -- in page order (the first 2000), case-insensitive; page is 1-based, context the text
// around the match and col_start/col_end its span in it (1-based, end
// exclusive). nil if buffer_id isn't a PDF. The document's text is read
// once, on the first search, so searching per keystroke is cheap.
int l_pdf_find(lua_State *L) {
    const std::vector<PdfTextMatch> *matches = GetEditor(L)->PdfFind(BufferArg(L, 1), luaL_checkstring(L, 2));
    if (!matches) {
        lua_pushnil(L);
        return 1;
    }
    const size_t shown = std::min(matches->size(), kFindResultLimit);
    lua_createtable(L, static_cast<int>(shown), 0);
    for (size_t i = 0; i < shown; ++i) {
        const PdfTextMatch &m = (*matches)[i];
        PushFindResult(L, m.context, m.context_hl_start, m.context_hl_end, m.page + 1);
        lua_rawseti(L, -2, static_cast<int>(i) + 1);
    }
    lua_pushinteger(L, static_cast<lua_Integer>(matches->size()));
    return 2;
}

// mep.pdf_preview_match(buffer_id, index): previews result `index` of the last mep.pdf_find, rendered, in the picker
// (on its page, the match marked); nil clears the preview.
int l_pdf_preview_match(lua_State *L) {
    GetEditor(L)->SetPickerDocPreview(Editor::PickerDocPreview::kPdf, BufferArg(L, 1), MatchIndexArg(L, 2));
    return 0;
}

// mep.pdf_goto_match(buffer_id, index): jumps to result `index` of the last mep.pdf_find and highlights them all
// -- n/p in the pane then step through them, Esc clears them.
int l_pdf_goto_match(lua_State *L) {
    GetEditor(L)->PdfGotoMatch(BufferArg(L, 1), MatchIndexArg(L, 2));
    return 0;
}

// mep.pdf_fit_page([buffer_id]): fits the whole page in each pane showing
// the PDF (default: the current buffer), the `=` key's zoom -- at once, or
// for a pane not drawn yet, once it knows its size. The Run button uses it
// to show a freshly built slide deck a whole slide at a time.
/**
 * @brief Implements mep.native_file_dialog([dir]): the platform's own modal "open file" dialog (file_dialog.h).
 * @param L Lua state; optional arg 1 is the directory it opens in.
 * @return Number of values pushed (1: the chosen path, or nil when cancelled or when there is no native dialog;
 *         2nd: false when this platform has none, so the caller can fall back to mep's own picker).
 */
int l_native_file_dialog(lua_State *L) {
    if (!mep::file_dialog::Available()) {
        lua_pushnil(L);
        lua_pushboolean(L, 0);
        return 2;
    }
    const std::string path = mep::file_dialog::Open(luaL_optstring(L, 1, ""));
    if (path.empty()) lua_pushnil(L);
    else lua_pushstring(L, path.c_str());
    lua_pushboolean(L, 1);
    return 2;
}

/**
 * @brief Implements mep.pdf_fit_page([buffer_id]): fits the page to its pane(s) (Editor::RequestPdfFitPage).
 * @param L Lua state; optional arg 1 is the buffer id.
 * @return 0.
 */
int l_pdf_fit_page(lua_State *L) {
    Editor *ed = GetEditor(L);
    ed->RequestPdfFitPage(lua_isnoneornil(L, 1) ? ed->CurrentBufferId() : static_cast<int>(luaL_checkinteger(L, 1)));
    return 0;
}

// mep.pdf_current_page(buffer_id) -> 1-indexed current page, or 0 if
// buffer_id isn't a PDF pane. Lets the Structure sidebar highlight the
// bookmark closest to the page currently on screen, the PDF-outline
// equivalent of mep_structure_current_index's cursor-row-based "current
// item" highlight for text buffers.
int l_pdf_current_page(lua_State *L) {
    int buffer_id = static_cast<int>(luaL_checkinteger(L, 1));
    const PdfSession *sess = GetEditor(L)->AnyPdfSessionForBuffer(buffer_id);
    lua_pushinteger(L, sess ? sess->page + 1 : 0);
    return 1;
}

// mep.pdf_selection() -> {text=, page=, file=, source=} for the focused PDF
// pane's current selection (the keyboard `v` one, else a finished mouse
// drag), or nil when nothing is selected. `page` is 1-based, the number
// the pane's own page box counts by. The same text `y` copies and the
// same passage K/A quote to a model, so a user script can do its own
// thing with a selection without re-deriving any of it.
int l_pdf_selection(lua_State *L) {
    Editor *ed = GetEditor(L);
    // Mutable because the highlight fallback below hit-tests annotations
    // (Editor::ActiveAnnotTarget).
    PdfSession *sess = ed->GetPdfMutable(ed->ActivePaneId());
    if (!sess) return luaL_error(L, "not a PDF pane");
    // Deliberately PdfAskPassage, not PdfSelectionText: the `K`/`A`/`C`
    // keys resolve their passage through it, and the :MepPdfAsk/Discuss/
    // Claude commands reach it through here -- the two surfaces answering
    // "which passage?" differently is exactly the confusion this feature
    // has already caused once.
    std::string text;
    std::string source;
    int page = -1;
    if (!ed->PdfAskPassage(*sess, &text, &page, &source)) {
        lua_pushnil(L);
        return 1;
    }
    lua_newtable(L);
    lua_pushlstring(L, text.data(), text.size());
    lua_setfield(L, -2, "text");
    lua_pushinteger(L, page + 1);
    lua_setfield(L, -2, "page");
    // Which of the three sources the passage came from ("selection", "the
    // highlight here", "the newest highlight on this page") -- so a script,
    // or a transcript, can say what was actually asked about.
    lua_pushlstring(L, source.data(), source.size());
    lua_setfield(L, -2, "source");
    const int bid = sess->buffer_id;
    lua_pushstring(L, ed->BufferFilenameForLua(bid).c_str());
    lua_setfield(L, -2, "file");
    return 1;
}

// mep.pdf_caret() -> {page=, row=, col=, rows=, left=, top=, right=,
// bottom=, screen_top=, screen_bottom=, viewport_h=, text=} for the
// focused PDF pane's annotate-mode caret, or nil when there is none.
// `page`, `row` and `col` are 1-based; left..bottom are the glyph's box
// in PDF points (y up); screen_top/screen_bottom are pixels below the
// viewport's top edge, so the caret is in view when both lie within
// [0, viewport_h].
int l_pdf_caret(lua_State *L) {
    Editor::PdfCaretReport r;
    if (!GetEditor(L)->PdfCaretState(&r)) {
        lua_pushnil(L);
        return 1;
    }
    lua_newtable(L);
    auto set_int = [&](const char *k, int v) {
        lua_pushinteger(L, v);
        lua_setfield(L, -2, k);
    };
    auto set_num = [&](const char *k, double v) {
        lua_pushnumber(L, v);
        lua_setfield(L, -2, k);
    };
    set_int("page", r.page + 1);
    set_int("row", r.row + 1);
    set_int("col", r.col + 1);
    set_int("rows", r.rows);
    set_num("left", r.left);
    set_num("top", r.top);
    set_num("right", r.right);
    set_num("bottom", r.bottom);
    set_num("screen_top", r.screen_top);
    set_num("screen_bottom", r.screen_bottom);
    set_int("viewport_h", r.viewport_h);
    lua_pushlstring(L, r.text.data(), r.text.size());
    lua_setfield(L, -2, "text");
    return 1;
}

// mep.pdf_caret_keys(keys) -> n: types each character of `keys` as an
// annotate-mode caret key (h/l/j/k/w/b/e/0/$, g for gg, G, v) on the
// focused PDF pane, as the keyboard would; returns how many applied.
int l_pdf_caret_keys(lua_State *L) {
    size_t len = 0;
    const char *keys = luaL_checklstring(L, 1, &len);
    Editor *ed = GetEditor(L);
    int applied = 0;
    for (size_t i = 0; i < len; ++i)
        if (ed->PdfCaretKey(static_cast<unsigned char>(keys[i]))) ++applied;
    lua_pushinteger(L, applied);
    return 1;
}

// mep.pdf_yank(): copies the focused PDF pane's selection to the unnamed
// register and the system clipboard -- what `y` does in annotate mode.
int l_pdf_yank(lua_State *L) {
    if (!GetEditor(L)->PdfYankCurrentSelection()) return luaL_error(L, "not a PDF pane");
    return 0;
}

// mep.pdf_page_text([n]) -> the text of page `n` (1-based; the focused
// pane's current page when omitted) in visual reading order. What a
// short quoted passage's surrounding context is taken from.
int l_pdf_page_text(lua_State *L) {
    Editor *ed = GetEditor(L);
    PdfSession *sess = ed->GetPdfMutable(ed->ActivePaneId());
    if (!sess || !sess->doc) return luaL_error(L, "not a PDF pane");
    const int page = lua_isnoneornil(L, 1) ? sess->page : static_cast<int>(luaL_checkinteger(L, 1)) - 1;
    const std::string text = sess->doc->PageText(page);
    lua_pushlstring(L, text.data(), text.size());
    return 1;
}

// mep.pdf_page_text_quality([page]) -> degenerate, chars, distinct, digits
//
// Whether a page's extracted text is actually text, plus the numbers
// behind the verdict. See text_quality.h: some PDFs map their glyphs to
// arbitrary letters, so a page comes back as "D D C D DD D" with
// nothing technically missing -- and a prompt quoting that is worse
// than useless. The ask route uses this to decide whether to send the
// page's words or the page itself as a picture.
int l_pdf_page_text_quality(lua_State *L) {
    Editor *ed = GetEditor(L);
    PdfSession *sess = ed->GetPdfMutable(ed->ActivePaneId());
    if (!sess || !sess->doc) return luaL_error(L, "not a PDF pane");
    const int page = lua_isnoneornil(L, 1) ? sess->page : static_cast<int>(luaL_checkinteger(L, 1)) - 1;
    if (page < 0 || page >= sess->doc->PageCount()) return luaL_error(L, "no such page");
    const textq::Quality q = textq::Measure(sess->doc->PageText(page));
    lua_pushboolean(L, q.Degenerate() ? 1 : 0);
    lua_pushinteger(L, static_cast<lua_Integer>(q.chars));
    lua_pushinteger(L, static_cast<lua_Integer>(q.distinct));
    lua_pushinteger(L, static_cast<lua_Integer>(q.digits));
    return 4;
}

// mep.pdf_page_png([page], [scale], [x0, y0, x1, y1]) -> one page rendered to a base64 PNG, with its pixel width and height
//
// Ready to go into a model request as an image block.
//
// This is the answer for a page whose text cannot be extracted at all.
// A scanned book is a stencil image with no glyphs in it, so there is
// nothing to select and nothing for PageText to return -- and a PDF
// whose fonts are Type 3 bitmaps, or whose images are JPEG 2000 (which
// mep does not decode), is in the same position. Asking a model about
// such a page used to send it a prompt quoting an empty passage. Sending
// the picture instead is the only thing that can work.
//
// Returns nil plus a reason when the page rendered blank -- which is
// what an unsupported image format (JPEG 2000) produces, and sending a
// blank rectangle for a model to describe is worse than saying so.
//
// `page` is 1-based (as everywhere in the Lua API); default is the page
// on screen. `scale` is px per point, default 2.0 -- the viewer's own
// baseline, and enough for a model to read body text. The optional rect
// is in the page's own POINT space (y-up, origin bottom-left, the same
// space mep.pdf_selection's geometry uses), and crops the result; with
// no rect the whole page is sent.
int l_pdf_page_png(lua_State *L) {
    Editor *ed = GetEditor(L);
    PdfSession *sess = ed->GetPdfMutable(ed->ActivePaneId());
    if (!sess || !sess->doc) return luaL_error(L, "not a PDF pane");
    const int page = lua_isnoneornil(L, 1) ? sess->page : static_cast<int>(luaL_checkinteger(L, 1)) - 1;
    if (page < 0 || page >= sess->doc->PageCount()) return luaL_error(L, "no such page");
    double scale = lua_isnoneornil(L, 2) ? 2.0 : luaL_checknumber(L, 2);
    // Clamped rather than rejected: a caller asking for an absurd scale
    // wants the biggest sensible image, not an error, and the renderer
    // reduces the scale itself past 8192px either way.
    scale = std::clamp(scale, 0.1, 8.0);

    std::vector<unsigned char> rgba;
    int w = 0, h = 0;
    if (!sess->doc->RenderPage(page, static_cast<float>(scale), rgba, w, h) || w <= 0 || h <= 0)
        return luaL_error(L, "could not render page");

    // Optional crop, point space -> this raster's pixels. Rendering the
    // whole page and cropping (rather than rendering just the region)
    // keeps this on PdfDoc::RenderPage's one well-tested path, and the
    // page is being rendered for the viewer anyway.
    int cx0 = 0, cy0 = 0, cw = w, ch = h;
    if (!lua_isnoneornil(L, 3)) {
        const double px0 = luaL_checknumber(L, 3), py0 = luaL_checknumber(L, 4);
        const double px1 = luaL_checknumber(L, 5), py1 = luaL_checknumber(L, 6);
        const double page_h = sess->doc->PageHeightPt(page);
        // Point space is y-up; the raster is y-down.
        const double left = std::min(px0, px1), right = std::max(px0, px1);
        const double top_pt = std::max(py0, py1), bot_pt = std::min(py0, py1);
        cx0 = static_cast<int>(std::floor(left * scale));
        cy0 = static_cast<int>(std::floor((page_h - top_pt) * scale));
        int cx1 = static_cast<int>(std::ceil(right * scale));
        int cy1 = static_cast<int>(std::ceil((page_h - bot_pt) * scale));
        // A little margin, so a tight selection box does not clip the
        // glyphs' own ink, and so a model sees a word's context.
        const int pad = static_cast<int>(8.0 * scale);
        cx0 = std::clamp(cx0 - pad, 0, w - 1);
        cy0 = std::clamp(cy0 - pad, 0, h - 1);
        cx1 = std::clamp(cx1 + pad, cx0 + 1, w);
        cy1 = std::clamp(cy1 + pad, cy0 + 1, h);
        cw = cx1 - cx0;
        ch = cy1 - cy0;
    }

    const unsigned char *pixels = rgba.data();
    std::vector<unsigned char> cropped;
    if (cx0 != 0 || cy0 != 0 || cw != w || ch != h) {
        cropped.resize(static_cast<size_t>(cw) * static_cast<size_t>(ch) * 4);
        for (int y = 0; y < ch; ++y)
            std::memcpy(&cropped[static_cast<size_t>(y) * static_cast<size_t>(cw) * 4],
                        &rgba[(static_cast<size_t>(y + cy0) * static_cast<size_t>(w) + static_cast<size_t>(cx0)) * 4],
                        static_cast<size_t>(cw) * 4);
        pixels = cropped.data();
    }

    // A page that rendered to nothing must not be sent. mep refuses some
    // image formats outright (JPEG 2000), and a scanned book in one of
    // them renders as blank white paper with no warning anywhere -- so
    // the picture would be a blank rectangle and the model would
    // faithfully describe an empty page. Better to say the page cannot
    // be read. A genuinely blank page lands here too, which is also the
    // right answer: there is nothing to ask about.
    bool uniform = true;
    if (cw > 0 && ch > 0) {
        const unsigned char *first = pixels;
        for (int y = 0; y < ch && uniform; ++y) {
            const unsigned char *row = pixels + static_cast<size_t>(y) * static_cast<size_t>(cw) * 4;
            for (int x = 0; x < cw; ++x) {
                const unsigned char *q = row + static_cast<size_t>(x) * 4;
                if (q[0] != first[0] || q[1] != first[1] || q[2] != first[2]) {
                    uniform = false;
                    break;
                }
            }
        }
    }
    if (uniform) {
        lua_pushnil(L);
        lua_pushstring(L, "the page rendered blank (an unsupported image format, or an empty page)");
        return 2;
    }

    const std::string png = png::Encode(cw, ch, 4, pixels, cw * 4);
    if (png.empty()) return luaL_error(L, "could not encode PNG");
    const std::string b64 = base64::Encode(reinterpret_cast<const unsigned char *>(png.data()), png.size());
    lua_pushlstring(L, b64.data(), b64.size());
    lua_pushinteger(L, cw);
    lua_pushinteger(L, ch);
    return 3;
}

// mep.office_theme([on]) -> on: theme colours (Ctrl-R) set, or read.
// On, the current pane's document is drawn as the editor's page; off, as
// its own white paper.
int l_office_theme(lua_State *L) {
    Editor *ed = GetEditor(L);
    OfficeSession *s = ed->GetOfficeMutable(ed->CurrentBufferId());
    if (!s) return luaL_error(L, "not an office document buffer (open a .docx, .odt or .rtf)");
    if (!lua_isnoneornil(L, 1)) s->theme_colors = lua_toboolean(L, 1) != 0;
    lua_pushboolean(L, s->theme_colors);
    return 1;
}
// mep.office_reload(path): re-reads local file `path` (docx or odt) and
// re-decodes it INTO the current pane's existing OfficeSession in place
// (Editor::ReloadOfficeBuffer) -- same role mep.html_reload/mep.pdf_reload
// play for their own formats. A no-op (with a notification) if the
// current pane isn't an office pane, or if `path` can't be read.
int l_office_reload(lua_State *L) {
    const char *path = luaL_checkstring(L, 1);
#if !defined(__EMSCRIPTEN__)
    Editor *ed = GetEditor(L);
    int buffer_id = ed->CurrentBufferId();
    if (!ed->GetOffice(buffer_id)) {
        ed->Notify("Not an office document pane", Editor::NotifyLevel::Warn);
        return 0;
    }
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        ed->Notify("Can't open \"" + std::string(path) + "\"", Editor::NotifyLevel::Error);
        return 0;
    }
    std::vector<unsigned char> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    ed->ReloadOfficeBuffer(buffer_id, path, bytes.data(), bytes.size());
#else
    GetEditor(L)->Notify("mep.office_reload: not supported in the wasm build", Editor::NotifyLevel::Error);
#endif
    return 0;
}

// mep.doc_export_html_to_latex(html, title, author, base_dir): thin
// binding over doc_export.h's ExportHtmlToLatex -- see its own header for
// the actual conversion. Pure string in, string out, no I/O of its own
// (kBuiltinOrgExport, main.cpp, writes the returned LaTeX to a .tex file
// itself, then compiles it through mep.tex_compile, the TeX switch
// mep_org_latex_render uses for math-fragment previews too). Native + wasm both fine here -- no
// filesystem access except reading a local <img src>, guarded the same
// way ExportHtmlToOdt below already is.
int l_doc_export_html_to_latex(lua_State *L) {
    const char *html = luaL_checkstring(L, 1);
    const char *title = luaL_optstring(L, 2, "");
    const char *author = luaL_optstring(L, 3, "");
    const char *base_dir = luaL_optstring(L, 4, "");
    std::string latex = ExportHtmlToLatex(html, title, author, base_dir);
    lua_pushlstring(L, latex.data(), latex.size());
    return 1;
}

// mep.doc_export_html_to_odt(html, out_path, title, author, base_dir):
// thin binding over doc_export.h's ExportHtmlToOdt. Returns true on
// success; on failure returns false plus an error string (so a caller
// can `local ok, err = mep.doc_export_html_to_odt(...)`).
int l_doc_export_html_to_odt(lua_State *L) {
    const char *html = luaL_checkstring(L, 1);
    const char *out_path = luaL_checkstring(L, 2);
    const char *title = luaL_optstring(L, 3, "");
    const char *author = luaL_optstring(L, 4, "");
    const char *base_dir = luaL_optstring(L, 5, "");
#if !defined(__EMSCRIPTEN__)
    std::string error;
    bool ok = ExportHtmlToOdt(html, out_path, title, author, base_dir, error);
    lua_pushboolean(L, ok);
    if (ok) return 1;
    lua_pushlstring(L, error.data(), error.size());
    return 2;
#else
    // Same "no local filesystem outside the bridge" constraint as
    // mep.html_open above -- writing an arbitrary .odt to a native path
    // isn't meaningful in the wasm sandbox.
    lua_pushboolean(L, false);
    lua_pushliteral(L, "mep.doc_export_html_to_odt: not supported in the wasm build");
    return 2;
#endif
}

// Myers diff (NVIM_PARITY_PLAN.md Part IV Phase 17): DiffHunk/
// MyersDiffHunks moved to editor.h/editor.cpp so Editor::GitGutterRefresh
// (kBuiltinGit's own C++ port) can call it directly too -- this is now
// just the mep.diff_lines Lua marshaling wrapper around it.

int l_diff_lines(lua_State *L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    luaL_checktype(L, 2, LUA_TTABLE);
    std::vector<std::string> a, b;
    lua_Integer na = static_cast<lua_Integer>(lua_rawlen(L, 1));
    for (lua_Integer i = 1; i <= na; i++) {
        lua_rawgeti(L, 1, i);
        a.emplace_back(luaL_optstring(L, -1, ""));
        lua_pop(L, 1);
    }
    lua_Integer nb = static_cast<lua_Integer>(lua_rawlen(L, 2));
    for (lua_Integer i = 1; i <= nb; i++) {
        lua_rawgeti(L, 2, i);
        b.emplace_back(luaL_optstring(L, -1, ""));
        lua_pop(L, 1);
    }
    std::vector<DiffHunk> hunks = MyersDiffHunks(a, b);
    lua_newtable(L);
    for (size_t i = 0; i < hunks.size(); i++) {
        lua_newtable(L);
        lua_pushinteger(L, hunks[i].old_start);
        lua_setfield(L, -2, "old_start");
        lua_pushinteger(L, hunks[i].old_count);
        lua_setfield(L, -2, "old_count");
        lua_pushinteger(L, hunks[i].new_start);
        lua_setfield(L, -2, "new_start");
        lua_pushinteger(L, hunks[i].new_count);
        lua_setfield(L, -2, "new_count");
        lua_rawseti(L, -2, static_cast<int>(i) + 1);
    }
    return 1;
}

// mep.hint_jump() (Phase 13).
int l_hint_jump(lua_State *L) {
    GetEditor(L)->BeginHints();
    return 0;
}

// mep.quick_jump(query?): Editor::BeginQuickJump (TODO.org "quickjump
// capability") -- the typed-query jump kBuiltinQuickJump binds to `s`. An
// optional query is fed exactly as if typed (so a unique match jumps at
// once), which together with mep.quick_jump_matches()/quick_jump_pick()
// below makes the whole flow scriptable -- and testable over the agent
// socket without synthetic keyboard input.
int l_quick_jump(lua_State *L) {
    Editor *ed = GetEditor(L);
    ed->BeginQuickJump();
    if (lua_gettop(L) >= 1 && lua_isstring(L, 1)) ed->QuickJumpFeed(lua_tostring(L, 1));
    return 0;
}

// mep.quick_jump_matches() -> array of {pane_id=, row=, col=, label=}
// (row/col 1-indexed like mep.cursor(); label "" for an unlabeled match),
// active pane's matches first -- empty when quick jump isn't active.
int l_quick_jump_matches(lua_State *L) {
    const Editor *ed = GetEditor(L);
    lua_newtable(L);
    if (!ed->IsQuickJumpActive()) return 1;
    const std::vector<QuickJumpMatch> &matches = ed->QuickJumpMatches();
    for (size_t i = 0; i < matches.size(); i++) {
        lua_newtable(L);
        lua_pushinteger(L, matches[i].pane_id);
        lua_setfield(L, -2, "pane_id");
        lua_pushinteger(L, matches[i].row + 1);
        lua_setfield(L, -2, "row");
        lua_pushinteger(L, matches[i].col + 1);
        lua_setfield(L, -2, "col");
        lua_pushstring(L, matches[i].label.c_str());
        lua_setfield(L, -2, "label");
        lua_rawseti(L, -2, static_cast<int>(i) + 1);
    }
    return 1;
}

// mep.quick_jump_pick(label) -> true if a current match carried that label
// (and the jump happened, focusing its pane when it's another one).
int l_quick_jump_pick(lua_State *L) {
    lua_pushboolean(L, GetEditor(L)->QuickJumpPick(luaL_checkstring(L, 1)) ? 1 : 0);
    return 1;
}

// mep.platform() -> "linux"/"macos"/"windows"/"wasm" (Phase 13 URL open).
int l_platform(lua_State *L) {
#if defined(__EMSCRIPTEN__)
    lua_pushstring(L, "wasm");
#elif defined(__APPLE__)
    lua_pushstring(L, "macos");
#elif defined(_WIN32)
    lua_pushstring(L, "windows");
#else
    lua_pushstring(L, "linux");
#endif
    return 1;
}

// mep.scratch() / mep.toggle_zen() (Phase 12).
int l_scratch(lua_State *L) {
    GetEditor(L)->OpenScratchBuffer();
    return 0;
}
int l_toggle_zen(lua_State *L) {
    GetEditor(L)->ToggleZenMode();
    return 0;
}

/**
 * @brief Implements mep.menubar_toggle(): shows/hides the top menu bar, the same thing tapping mod1 does.
 * @param L Lua state.
 * @return Number of values pushed (0).
 */
int l_menubar_toggle(lua_State *L) {
    GetEditor(L)->ToggleMenuBar();
    return 0;
}
/**
 * @brief Implements mep.sidebars_toggle(): hides every sidebar (sidebar panes in every tab, docked sidebars) or shows them all again where they were.
 * @param L Lua state.
 * @return Number of values pushed (1: false when there was nothing to hide, else true).
 */
int l_sidebars_toggle(lua_State *L) {
    lua_pushboolean(L, GetEditor(L)->ToggleAllSidebars() ? 1 : 0);
    return 1;
}
/**
 * @brief Implements mep.sidebars_hidden(): whether mep.sidebars_toggle currently has the sidebars hidden.
 * @param L Lua state.
 * @return Number of values pushed (1: boolean).
 */
int l_sidebars_hidden(lua_State *L) {
    lua_pushboolean(L, GetEditor(L)->SidebarsHidden() ? 1 : 0);
    return 1;
}
/**
 * @brief Implements mep.titlebar_supported(): whether the window's own title bar (macOS's traffic-light strip) can be hidden here.
 * @param L Lua state.
 * @return Number of values pushed (1: boolean).
 */
int l_titlebar_supported(lua_State *L) {
    lua_pushboolean(L, gfx::SupportsWindowTitleBarToggle() ? 1 : 0);
    return 1;
}
/**
 * @brief Implements mep.titlebar_visible(): whether the window's own title bar is showing (always true where it can't be hidden).
 * @param L Lua state.
 * @return Number of values pushed (1: boolean).
 */
int l_titlebar_visible(lua_State *L) {
    lua_pushboolean(L, gfx::IsWindowTitleBarVisible() ? 1 : 0);
    return 1;
}
/**
 * @brief Implements mep.titlebar_set_visible(on): shows or hides the window's own title bar; a no-op where unsupported.
 * @param L Lua state; arg 1 is the boolean visibility.
 * @return Number of values pushed (0).
 */
int l_titlebar_set_visible(lua_State *L) {
    gfx::SetWindowTitleBarVisible(lua_toboolean(L, 1) != 0);
    return 0;
}
/**
 * @brief Implements mep.border_toggle(): hides the menu bar, tab bar and status line together if any is showing, otherwise shows all three.
 * @param L Lua state.
 * @return Number of values pushed (0).
 */
int l_border_toggle(lua_State *L) {
    GetEditor(L)->ToggleBorder();
    return 0;
}
/**
 * @brief Implements mep.tabbar_toggle(): shows/hides the tab bar at the top of the window.
 * @param L Lua state.
 * @return Number of values pushed (0).
 */
int l_tabbar_toggle(lua_State *L) {
    Editor *ed = GetEditor(L);
    ed->SetTabBarVisible(!ed->IsTabBarVisible());
    return 0;
}
/**
 * @brief Implements mep.tabbar_set_visible(on): shows or hides the tab bar outright.
 * @param L Lua state; arg 1 is whether the bar is shown.
 * @return Number of values pushed (0).
 */
int l_tabbar_set_visible(lua_State *L) {
    GetEditor(L)->SetTabBarVisible(lua_toboolean(L, 1) != 0);
    return 0;
}
/**
 * @brief Implements mep.tabbar_visible(): returns whether the tab bar is shown (zen mode aside).
 * @param L Lua state.
 * @return Number of values pushed (1: the visibility flag).
 */
int l_tabbar_visible(lua_State *L) {
    lua_pushboolean(L, GetEditor(L)->IsTabBarVisible());
    return 1;
}
/**
 * @brief Implements mep.statusbar_toggle(): shows/hides the status line at the foot of the window.
 * @param L Lua state.
 * @return Number of values pushed (0).
 */
int l_statusbar_toggle(lua_State *L) {
    Editor *ed = GetEditor(L);
    ed->SetStatusBarVisible(!ed->IsStatusBarVisible());
    return 0;
}
/**
 * @brief Implements mep.statusbar_set_visible(on): shows or hides the status line outright.
 * @param L Lua state; arg 1 is whether the line is shown.
 * @return Number of values pushed (0).
 */
int l_statusbar_set_visible(lua_State *L) {
    GetEditor(L)->SetStatusBarVisible(lua_toboolean(L, 1) != 0);
    return 0;
}
/**
 * @brief Implements mep.statusbar_visible(): returns whether the status line is shown (zen mode aside).
 * @param L Lua state.
 * @return Number of values pushed (1: the visibility flag).
 */
int l_statusbar_visible(lua_State *L) {
    lua_pushboolean(L, GetEditor(L)->IsStatusBarVisible());
    return 1;
}
/**
 * @brief Implements mep.panebar_toggle(): shows/hides the header strip above every pane.
 * @param L Lua state.
 * @return Number of values pushed (0).
 */
int l_panebar_toggle(lua_State *L) {
    Editor *ed = GetEditor(L);
    ed->SetPaneBarVisible(!ed->IsPaneBarVisible());
    return 0;
}
/**
 * @brief Implements mep.panebar_set_visible(on): shows or hides the header strip above every pane outright.
 * @param L Lua state; arg 1 is whether the headers are shown.
 * @return Number of values pushed (0).
 */
int l_panebar_set_visible(lua_State *L) {
    GetEditor(L)->SetPaneBarVisible(lua_toboolean(L, 1) != 0);
    return 0;
}
/**
 * @brief Implements mep.panebar_visible(): returns whether the per-pane header strips are shown.
 * @param L Lua state.
 * @return Number of values pushed (1: the visibility flag).
 */
int l_panebar_visible(lua_State *L) {
    lua_pushboolean(L, GetEditor(L)->IsPaneBarVisible());
    return 1;
}
/**
 * @brief Implements mep.menubar_set_visible(on): shows or hides the top menu bar outright.
 * @param L Lua state; arg 1 is whether the bar is shown.
 * @return Number of values pushed (0).
 */
int l_menubar_set_visible(lua_State *L) {
    GetEditor(L)->SetMenuBarVisible(lua_toboolean(L, 1) != 0);
    return 0;
}
/**
 * @brief Implements mep.menubar_visible(): returns whether the top menu bar is currently shown.
 * @param L Lua state.
 * @return Number of values pushed (1: the visibility flag).
 */
int l_menubar_visible(lua_State *L) {
    lua_pushboolean(L, GetEditor(L)->IsMenuBarVisible() ? 1 : 0);
    return 1;
}
/**
 * @brief Implements mep.menubar_tap_toggle_set(on): enables/disables the bare mod1 (Alt) tap that toggles the menu bar.
 * @param L Lua state; arg 1 is whether a bare mod1 tap toggles the menu bar.
 * @return Number of values pushed (0).
 */
int l_menubar_tap_toggle_set(lua_State *L) {
    GetEditor(L)->SetMenuBarTapToggle(lua_toboolean(L, 1) != 0);
    return 0;
}
/**
 * @brief Implements mep.menubar_tap_toggle_enabled(): returns whether a bare mod1 tap toggles the menu bar.
 * @param L Lua state.
 * @return Number of values pushed (1: the flag).
 */
int l_menubar_tap_toggle_enabled(lua_State *L) {
    lua_pushboolean(L, GetEditor(L)->MenuBarTapToggleEnabled() ? 1 : 0);
    return 1;
}
// mep.sheet_next() / mep.sheet_prev() -- Lua-reachable equivalent of the
// Ctrl-PageDown/Ctrl-PageUp keys HandleSheetNormalInput already binds
// (spreadsheet-pane Phase 4), for whichkey/custom-mapping consumers.
int l_sheet_next(lua_State *L) {
    GetEditor(L)->NextSheet();
    return 0;
}
int l_sheet_prev(lua_State *L) {
    GetEditor(L)->PrevSheet();
    return 0;
}

// mep.sheet_* -- the spreadsheet pane's view layer, the same operations
// the :MepSheet* commands and the column-header menu drive. Rows and
// columns are 1-based here, as everywhere else in the Lua API, and are
// converted at this boundary rather than inside the editor.
//
// The read-side calls (sheet_info, sheet_col_width, sheet_stats) are not
// decoration: they are how tools/sheet_live_check.py can assert on what
// a keystroke actually did, since nothing else can ask a running mep
// what its grid currently looks like.

/**
 * @brief Returns the focused pane's spreadsheet session, raising a Lua error if the pane is not one.
 * @param L Lua state.
 * @return The session; never null (it raises instead).
 */
SheetSession *LuaSheet(lua_State *L) {
    Editor *ed = GetEditor(L);
    SheetSession *s = ed->GetSheetMutable(ed->CurrentBufferId());
    if (!s) luaL_error(L, "not a spreadsheet buffer (open a .csv, .xlsx or .ods)");
    return s;
}

/**
 * @brief Reads an optional 1-based column argument, defaulting to the cursor's column.
 * @param L Lua state.
 * @param idx Stack index of the argument.
 * @return The zero-based column index.
 */
int LuaSheetCol(lua_State *L, int idx) {
    if (lua_isnoneornil(L, idx)) return LuaSheet(L)->cursor_col;
    return static_cast<int>(luaL_checkinteger(L, idx)) - 1;
}

// mep.sheet_sort(col, kind, descending): kind is 'auto' (default), 'text'
// or 'number'.
int l_sheet_sort(lua_State *L) {
    Editor *ed = GetEditor(L);
    const int col = LuaSheetCol(L, 1);
    const std::string kind_name = luaL_optstring(L, 2, "auto");
    SheetSortKind kind = SheetSortKind::Auto;
    if (kind_name == "text" || kind_name == "alpha") kind = SheetSortKind::Text;
    else if (kind_name == "number" || kind_name == "num" || kind_name == "numeric") kind = SheetSortKind::Number;
    ed->SheetSortColumn(ed->CurrentBufferId(), col, kind, lua_toboolean(L, 3) != 0);
    return 0;
}

int l_sheet_sort_clear(lua_State *L) {
    Editor *ed = GetEditor(L);
    ed->SheetSortClear(ed->CurrentBufferId());
    return 0;
}

// mep.sheet_filter(col, op, value): op is one of the ex-command's tokens
// ('=', '!=', '~', '!~', '>', '<', 'empty', 'nonempty', 're'), or 'oneof'
// with a table of values for the header menu's checklist.
int l_sheet_filter(lua_State *L) {
    Editor *ed = GetEditor(L);
    SheetFilter f;
    f.col = LuaSheetCol(L, 1);
    const std::string op = luaL_checkstring(L, 2);
    if (op == "oneof") {
        f.op = SheetFilterOp::OneOf;
        luaL_checktype(L, 3, LUA_TTABLE);
        const lua_Integer n = static_cast<lua_Integer>(lua_rawlen(L, 3));
        for (lua_Integer i = 1; i <= n; i++) {
            lua_rawgeti(L, 3, i);
            if (lua_isstring(L, -1)) f.values.push_back(lua_tostring(L, -1));
            lua_pop(L, 1);
        }
    } else if (!ParseSheetFilterOp(op, &f.op)) {
        return luaL_error(L, "unknown filter operator '%s'", op.c_str());
    } else {
        f.value = luaL_optstring(L, 3, "");
    }
    ed->SheetAddFilter(ed->CurrentBufferId(), f);
    return 0;
}

int l_sheet_filter_clear(lua_State *L) {
    Editor *ed = GetEditor(L);
    const int col = lua_isnoneornil(L, 1) ? -1 : static_cast<int>(luaL_checkinteger(L, 1)) - 1;
    ed->SheetClearFilters(ed->CurrentBufferId(), col);
    return 0;
}

// mep.sheet_freeze(rows, cols): no arguments freezes everything above and
// left of the cursor.
int l_sheet_freeze(lua_State *L) {
    Editor *ed = GetEditor(L);
    const int rows = lua_isnoneornil(L, 1) ? -1 : static_cast<int>(luaL_checkinteger(L, 1));
    const int cols = lua_isnoneornil(L, 2) ? (lua_isnoneornil(L, 1) ? -1 : 0) : static_cast<int>(luaL_checkinteger(L, 2));
    ed->SheetFreeze(ed->CurrentBufferId(), rows, cols);
    return 0;
}

// mep.sheet_zoom([factor]) -- multiplies by `factor`, or resets when given
// nothing; returns the resulting zoom either way, so it reads as well as
// it writes.
int l_sheet_zoom(lua_State *L) {
    Editor *ed = GetEditor(L);
    if (!lua_isnoneornil(L, 1)) {
        const double factor = luaL_checknumber(L, 1);
        if (factor <= 0) return luaL_error(L, "zoom factor must be positive");
        ed->SheetZoomBy(ed->CurrentBufferId(), static_cast<float>(factor));
    }
    lua_pushnumber(L, static_cast<double>(LuaSheet(L)->zoom));
    return 1;
}

int l_sheet_zoom_reset(lua_State *L) {
    Editor *ed = GetEditor(L);
    ed->SheetZoomReset(ed->CurrentBufferId());
    return 0;
}

// mep.sheet_autofit([col]) -- no argument fits every column.
int l_sheet_autofit(lua_State *L) {
    Editor *ed = GetEditor(L);
    const int col = lua_isnoneornil(L, 1) ? -1 : static_cast<int>(luaL_checkinteger(L, 1)) - 1;
    ed->SheetRequestAutofit(ed->CurrentBufferId(), col);
    return 0;
}

// mep.sheet_fit_rows([row]) -- fit a row's height to its wrapped text; no
// argument fits every row.
int l_sheet_fit_rows(lua_State *L) {
    Editor *ed = GetEditor(L);
    const int row = lua_isnoneornil(L, 1) ? -1 : static_cast<int>(luaL_checkinteger(L, 1)) - 1;
    ed->SheetRequestRowFit(ed->CurrentBufferId(), row);
    return 0;
}

// mep.sheet_wrap() -- toggle every row between one line and its wrapped
// text. Returns whether wrapping is now on.
int l_sheet_wrap(lua_State *L) {
    Editor *ed = GetEditor(L);
    ed->SheetToggleWrap(ed->CurrentBufferId());
    const SheetView *v = ed->SheetViewFor(ed->CurrentBufferId());
    lua_pushboolean(L, v && v->wrapped);
    return 1;
}

// mep.sheet_resize_step(direction) -- in a sheet, narrow/widen the cursor's
// column ("left"/"right") or shorten/heighten its row ("up"/"down"), the
// way mod1+Shift+hjkl resizes a pane. Returns false outside a sheet, so a
// binding can fall back to resizing the pane.
int l_sheet_resize_step(lua_State *L) {
    lua_pushboolean(L, GetEditor(L)->SheetResizeStep(luaL_checkstring(L, 1)) ? 1 : 0);
    return 1;
}

// mep.sheet_toggle_text() -- switch a .csv buffer between the grid and its
// plain text. Returns whether it is now a grid.
int l_sheet_toggle_text(lua_State *L) {
    Editor *ed = GetEditor(L);
    ed->SheetToggleText(ed->CurrentBufferId());
    lua_pushboolean(L, ed->IsSheetBuffer(ed->CurrentBufferId()));
    return 1;
}

// mep.sheet_col_width(col [, px]) / mep.sheet_row_height(row [, px]) --
// set when given a size, read otherwise. Sizes are unzoomed pixels.
int l_sheet_col_width(lua_State *L) {
    Editor *ed = GetEditor(L);
    const int col = LuaSheetCol(L, 1);
    if (!lua_isnoneornil(L, 2)) ed->SheetSetColumnWidth(ed->CurrentBufferId(), col, static_cast<int>(luaL_checkinteger(L, 2)));
    const SheetView *v = ed->SheetViewFor(ed->CurrentBufferId());
    lua_pushinteger(L, v ? SheetStoredColWidth(*v, col) : kSheetColWidth);
    return 1;
}

int l_sheet_row_height(lua_State *L) {
    Editor *ed = GetEditor(L);
    const int row = lua_isnoneornil(L, 1) ? LuaSheet(L)->cursor_row : static_cast<int>(luaL_checkinteger(L, 1)) - 1;
    if (!lua_isnoneornil(L, 2)) ed->SheetSetRowHeightPx(ed->CurrentBufferId(), row, static_cast<int>(luaL_checkinteger(L, 2)));
    const SheetView *v = ed->SheetViewFor(ed->CurrentBufferId());
    lua_pushinteger(L, v ? SheetStoredRowHeight(*v, row) : kSheetRowHeight);
    return 1;
}

// mep.sheet_stats([col]) -> table of counts and, for a numeric column,
// sum/mean/min/max. Also writes the one-line form to the status area, so
// the key binding and the Lua call show the same thing.
int l_sheet_stats(lua_State *L) {
    Editor *ed = GetEditor(L);
    SheetSession *sess = LuaSheet(L);
    const int col = LuaSheetCol(L, 1);
    ed->SheetReportStats(ed->CurrentBufferId(), col);
    const SheetView *v = ed->SheetViewFor(ed->CurrentBufferId());
    if (!v) return 0;
    const SheetColumnStats st =
        SheetComputeStats(sess->wb, sess->active_sheet, *v, col, v->freeze_rows, SheetDisplayCount(*v) - 1);
    lua_newtable(L);
    /**
     * @brief Sets one integer field on the table at the top of the stack.
     * @param key Field name.
     * @param value Field value.
     */
    auto put_int = [&](const char *key, long long value) {
        lua_pushinteger(L, static_cast<lua_Integer>(value));
        lua_setfield(L, -2, key);
    };
    /**
     * @brief Sets one number field on the table at the top of the stack.
     * @param key Field name.
     * @param value Field value.
     */
    auto put_num = [&](const char *key, double value) {
        lua_pushnumber(L, value);
        lua_setfield(L, -2, key);
    };
    put_int("count", st.count);
    put_int("nonempty", st.nonempty);
    put_int("numeric", st.numeric);
    put_int("distinct", st.distinct);
    put_num("sum", st.sum);
    put_num("mean", st.mean);
    put_num("min", st.min);
    put_num("max", st.max);
    return 1;
}

// mep.sheet_find(query [, forward]) -- moves the cursor to the next
// matching cell and returns whether one was found.
int l_sheet_find(lua_State *L) {
    Editor *ed = GetEditor(L);
    const std::string q = luaL_optstring(L, 1, "");
    const bool forward = lua_isnoneornil(L, 2) ? true : lua_toboolean(L, 2) != 0;
    lua_pushboolean(L, ed->SheetFind(ed->CurrentBufferId(), q, forward) ? 1 : 0);
    return 1;
}

// mep.sheet_apply([force]) -- rewrites the cells into the order the view
// is showing. The one mep.sheet_* call that is an edit.
int l_sheet_apply(lua_State *L) {
    Editor *ed = GetEditor(L);
    lua_pushboolean(L, ed->SheetApplyViewOrder(ed->CurrentBufferId(), lua_toboolean(L, 1) != 0) ? 1 : 0);
    return 1;
}

// mep.sheet_info() -> everything about the pane's current state, in one
// call. Rows and columns 1-based; `display_rows` is the sheet row shown at
// each display position, which is what makes a sort assertable from
// outside the process.
int l_sheet_info(lua_State *L) {
    Editor *ed = GetEditor(L);
    SheetSession *sess = LuaSheet(L);
    const SheetView *v = ed->SheetViewFor(ed->CurrentBufferId());
    lua_newtable(L);
    /**
     * @brief Sets one integer field on the table at the top of the stack.
     * @param key Field name.
     * @param value Field value.
     */
    auto put_int = [&](const char *key, long long value) {
        lua_pushinteger(L, static_cast<lua_Integer>(value));
        lua_setfield(L, -2, key);
    };
    put_int("sheet", sess->active_sheet + 1);
    put_int("sheets", static_cast<long long>(sess->wb.sheets.size()));
    put_int("cursor_row", sess->cursor_row + 1);
    put_int("cursor_col", sess->cursor_col + 1);
    put_int("scroll_display", sess->scroll_disp + 1);
    // Which column-header menu is open (0 == none), so the live check can
    // assert that a click opened one rather than only screenshotting it.
    put_int("menu_col", sess->header_menu_col + 1);
    // Where the grid actually is on screen, and how it is split. Exposed
    // so a caller driving the mouse can aim at a real column boundary or a
    // real cell instead of guessing at pane chrome it cannot see -- which
    // is the difference between a mouse test that checks the feature and
    // one that checks the tester's arithmetic.
    put_int("grid_x", static_cast<long long>(std::lround(sess->grid_x)));
    put_int("grid_y", static_cast<long long>(std::lround(sess->grid_y)));
    put_int("grid_w", static_cast<long long>(std::lround(sess->grid_w)));
    put_int("grid_h", static_cast<long long>(std::lround(sess->grid_h)));
    if (v) {
        const SheetPaneMetrics pm = SheetMeasurePane(MakeSheetGeom(*v, sess->zoom), static_cast<int>(sess->grid_w),
                                                     static_cast<int>(sess->grid_h));
        put_int("header_w", pm.header_w);
        put_int("col_header_h", pm.col_header_h);
        put_int("frozen_w", pm.frozen_w);
        put_int("frozen_h", pm.frozen_h);
    }
    put_int("scroll_col", sess->scroll_col + 1);
    // The in-cell editor: whether a cell is open, its text so far, the
    // caret (a byte offset), and where it was drawn -- so a test can click
    // inside the cell being edited.
    lua_pushboolean(L, sess->editing ? 1 : 0);
    lua_setfield(L, -2, "editing");
    lua_pushstring(L, sess->edit_buffer.c_str());
    lua_setfield(L, -2, "edit_text");
    put_int("edit_caret", sess->edit_cursor);
    put_int("edit_box_x", static_cast<long long>(std::lround(sess->edit_box_x)));
    put_int("edit_box_y", static_cast<long long>(std::lround(sess->edit_box_y)));
    put_int("edit_box_w", static_cast<long long>(std::lround(sess->edit_box_w)));
    put_int("edit_box_h", static_cast<long long>(std::lround(sess->edit_box_h)));
    put_int("edit_text_x", static_cast<long long>(std::lround(sess->edit_text_x)));
    lua_pushnumber(L, static_cast<double>(sess->edit_char_w));
    lua_setfield(L, -2, "edit_char_w");
    lua_pushnumber(L, static_cast<double>(sess->zoom));
    lua_setfield(L, -2, "zoom");
    if (!sess->wb.sheets.empty()) {
        const Sheet &sh = sess->wb.sheets[static_cast<size_t>(sess->active_sheet)];
        put_int("max_row", sh.max_row + 1);
        put_int("max_col", sh.max_col + 1);
    }
    if (v) {
        put_int("visible_rows", v->visible_rows);
        put_int("total_rows", v->total_rows);
        put_int("freeze_rows", v->freeze_rows);
        put_int("freeze_cols", v->freeze_cols);
        put_int("filters", static_cast<long long>(v->filters.size()));
        put_int("sort_col", v->sort.col < 0 ? 0 : v->sort.col + 1);
        lua_pushboolean(L, v->sort.descending ? 1 : 0);
        lua_setfield(L, -2, "sort_desc");
        put_int("col_width", SheetStoredColWidth(*v, sess->cursor_col));
        put_int("row_height", SheetStoredRowHeight(*v, sess->cursor_row));
        lua_pushstring(L, SheetViewSummary(*v).c_str());
        lua_setfield(L, -2, "summary");
        // The display order itself, capped so a 100k-row sheet does not
        // build a 100k-element Lua table nobody asked for.
        lua_newtable(L);
        const int cap = std::min(SheetDisplayCount(*v), 500);
        for (int d = 0; d < cap; d++) {
            lua_pushinteger(L, SheetRowAtDisplay(*v, d) + 1);
            lua_rawseti(L, -2, d + 1);
        }
        lua_setfield(L, -2, "display_rows");
    }
    return 1;
}

// mep.sheet_cell(row, col) -> the cell's displayed text, as the grid shows
// it (a formula's value, not its source).
int l_sheet_cell(lua_State *L) {
    Editor *ed = GetEditor(L);
    SheetSession *sess = LuaSheet(L);
    const int row = lua_isnoneornil(L, 1) ? sess->cursor_row : static_cast<int>(luaL_checkinteger(L, 1)) - 1;
    const int col = lua_isnoneornil(L, 2) ? sess->cursor_col : static_cast<int>(luaL_checkinteger(L, 2)) - 1;
    lua_pushstring(L, FormatCellValue(ed->EvaluateSheetCell(ed->CurrentBufferId(), row, col)).c_str());
    return 1;
}
// --- The presentation editor (src/editor_pres.cpp) -----------------------------
// mep.pres_* act on the focused pane's deck (a .pptx/.odp buffer); slide
// and shape numbers are 1-based, lengths EMU (914400 to the inch).
PresSession *LuaPres(lua_State *L) {
    Editor *ed = GetEditor(L);
    PresSession *s = ed->GetPresMutable(ed->CurrentBufferId());
    if (!s) luaL_error(L, "not a presentation buffer (open a .pptx or .odp, or :PresNew)");
    return s;
}
const char *PresKindName(pres::ShapeKind k) {
    switch (k) {
        case pres::ShapeKind::Text: return "text";
        case pres::ShapeKind::Rect: return "rect";
        case pres::ShapeKind::RoundRect: return "roundrect";
        case pres::ShapeKind::Ellipse: return "ellipse";
        case pres::ShapeKind::Line: return "line";
        case pres::ShapeKind::Image: return "image";
    }
    return "shape";
}
// mep.pres_info() -> {slide, slides, selected, mode, width, height, modified,
// caret_para, caret_off, shapes = {{kind, name, x, y, w, h, text, fill,
// line, font_pt, title, bold}}} for the current slide, or nil.
int l_pres_info(lua_State *L) {
    Editor *ed = GetEditor(L);
    PresSession *s = ed->GetPresMutable(ed->CurrentBufferId());
    if (!s) {
        lua_pushnil(L);
        return 1;
    }
    const pres::Slide *slide = ed->PresCurrentSlide(*s);
    lua_newtable(L);
    auto set_int = [&](const char *k, long v) {
        lua_pushinteger(L, static_cast<lua_Integer>(v));
        lua_setfield(L, -2, k);
    };
    set_int("slide", s->slide + 1);
    set_int("slides", static_cast<long>(s->doc.slides.size()));
    set_int("selected", s->selected + 1);
    set_int("width", s->doc.width);
    set_int("height", s->doc.height);
    set_int("caret_para", s->caret_para + 1);
    set_int("caret_off", s->caret_off);
    lua_pushstring(L, ed->CurrentMode() == Mode::PresInsert ? "insert" : "normal");
    lua_setfield(L, -2, "mode");
    lua_pushboolean(L, s->modified);
    lua_setfield(L, -2, "modified");
    lua_pushstring(L, slide->background.c_str());
    lua_setfield(L, -2, "background");
    lua_newtable(L);
    for (size_t i = 0; i < slide->shapes.size(); ++i) {
        const pres::Shape &sh = slide->shapes[i];
        lua_newtable(L);
        lua_pushstring(L, PresKindName(sh.kind));
        lua_setfield(L, -2, "kind");
        lua_pushstring(L, sh.name.c_str());
        lua_setfield(L, -2, "name");
        set_int("x", sh.x);
        set_int("y", sh.y);
        set_int("w", sh.w);
        set_int("h", sh.h);
        lua_pushstring(L, sh.PlainText().c_str());
        lua_setfield(L, -2, "text");
        lua_pushstring(L, sh.fill.c_str());
        lua_setfield(L, -2, "fill");
        lua_pushstring(L, sh.line.c_str());
        lua_setfield(L, -2, "line");
        lua_pushstring(L, sh.text_color.c_str());
        lua_setfield(L, -2, "text_color");
        lua_pushnumber(L, sh.font_pt);
        lua_setfield(L, -2, "font_pt");
        lua_pushboolean(L, sh.is_title);
        lua_setfield(L, -2, "title");
        bool bold = !sh.paras.empty(), any = false;
        for (const pres::Paragraph &p : sh.paras)
            for (const pres::TextRun &r : p.runs) {
                bold = bold && r.bold;
                any = true;
            }
        lua_pushboolean(L, bold && any);
        lua_setfield(L, -2, "bold");
        lua_rawseti(L, -2, static_cast<lua_Integer>(i) + 1);
    }
    lua_setfield(L, -2, "shapes");
    return 1;
}
int l_pres_new(lua_State *L) {
    lua_pushinteger(L, GetEditor(L)->NewPresentationBuffer(luaL_optstring(L, 1, "")));
    return 1;
}
int l_pres_goto(lua_State *L) {
    GetEditor(L)->PresGotoSlide(*LuaPres(L), static_cast<int>(luaL_checkinteger(L, 1)) - 1);
    return 0;
}
int l_pres_select(lua_State *L) {
    GetEditor(L)->PresSelect(*LuaPres(L), static_cast<int>(luaL_optinteger(L, 1, 0)) - 1);
    return 0;
}
int l_pres_add_slide(lua_State *L) {
    GetEditor(L)->PresAddSlide(*LuaPres(L), lua_toboolean(L, 1) != 0);
    return 0;
}
int l_pres_delete_slide(lua_State *L) {
    GetEditor(L)->PresDeleteSlide(*LuaPres(L));
    return 0;
}
// mep.pres_add_shape("text"|"rect"|"roundrect"|"ellipse"|"line") -- selected.
int l_pres_add_shape(lua_State *L) {
    const std::string k = luaL_checkstring(L, 1);
    pres::ShapeKind kind = pres::ShapeKind::Rect;
    if (k == "text") kind = pres::ShapeKind::Text;
    else if (k == "ellipse" || k == "oval") kind = pres::ShapeKind::Ellipse;
    else if (k == "roundrect") kind = pres::ShapeKind::RoundRect;
    else if (k == "line") kind = pres::ShapeKind::Line;
    Editor *ed = GetEditor(L);
    PresSession &s = *LuaPres(L);
    ed->PresAddShape(s, kind);
    // (A text box is added for typing into; from Lua, stay in PresNormal.)
    ed->PresEndText(s);
    lua_pushinteger(L, s.selected + 1);
    return 1;
}
int l_pres_delete_shape(lua_State *L) {
    GetEditor(L)->PresDeleteShape(*LuaPres(L));
    return 0;
}
int l_pres_set_text(lua_State *L) {
    GetEditor(L)->PresSetShapeText(*LuaPres(L), luaL_checkstring(L, 1));
    return 0;
}
int l_pres_set_geometry(lua_State *L) {
    Editor *ed = GetEditor(L);
    PresSession &s = *LuaPres(L);
    pres::Shape *sh = ed->PresSelectedShape(s);
    if (!sh) return luaL_error(L, "no shape selected");
    ed->PresPushUndo(s);
    sh->x = static_cast<long>(luaL_checkinteger(L, 1));
    sh->y = static_cast<long>(luaL_checkinteger(L, 2));
    sh->w = static_cast<long>(luaL_checkinteger(L, 3));
    sh->h = static_cast<long>(luaL_checkinteger(L, 4));
    ed->PresMarkModified(s);
    return 0;
}
// mep.pres_style("b"|"i"|"u"|"s")
int l_pres_style(lua_State *L) {
    GetEditor(L)->PresToggleStyle(*LuaPres(L), luaL_checkstring(L, 1)[0]);
    return 0;
}
int l_pres_font_size(lua_State *L) {
    GetEditor(L)->PresStepFontSize(*LuaPres(L), luaL_checknumber(L, 1));
    return 0;
}
int l_pres_align(lua_State *L) {
    const std::string a = luaL_checkstring(L, 1);
    GetEditor(L)->PresSetAlign(*LuaPres(L), a == "center" ? pres::Align::Center : a == "right" ? pres::Align::Right : pres::Align::Left);
    return 0;
}
// mep.pres_color("fill"|"text"|"outline"|"background", "#rrggbb" or "")
int l_pres_color(lua_State *L) {
    const std::string which = luaL_checkstring(L, 1);
    const std::string rgb = pres::NormalizeColor(luaL_optstring(L, 2, ""));
    Editor *ed = GetEditor(L);
    PresSession &s = *LuaPres(L);
    if (which == "background") ed->PresSetBackground(s, rgb);
    else ed->PresSetColor(s, which == "fill" ? 1 : which == "outline" ? 3 : 2, rgb);
    return 0;
}
// mep.pres_math(tex) -- :PresMath: inline maths at the caret while typing,
// else the selected equation's TeX, or a new equation.
int l_pres_math(lua_State *L) {
    GetEditor(L)->PresMath(*LuaPres(L), luaL_checkstring(L, 1));
    return 0;
}
// mep.pres_theme([on]) -> on: theme colours (Ctrl-R) set, or read.
int l_pres_theme(lua_State *L) {
    PresSession *s = LuaPres(L);
    if (!lua_isnoneornil(L, 1)) s->theme_colors = lua_toboolean(L, 1) != 0;
    lua_pushboolean(L, s->theme_colors);
    return 1;
}
int l_pres_undo(lua_State *L) {
    GetEditor(L)->PresUndo(*LuaPres(L));
    return 0;
}
int l_pres_redo(lua_State *L) {
    GetEditor(L)->PresRedo(*LuaPres(L));
    return 0;
}
// mep.on_frame(fn): fn runs once per frame -- the polling-based building
// block for debounced buffer-changed/buffer-saved consumers (see
// LuaEnv::RunFrameHooks in lua_env.h for why this is polling, not a
// synchronous edit-time callback).
int l_on_frame(lua_State *L) {
    luaL_checktype(L, 1, LUA_TFUNCTION);
    lua_pushvalue(L, 1);
    int ref = luaL_ref(L, LUA_REGISTRYINDEX);
    GetLuaEnv(L)->RegisterFrameHook(ref);
    return 0;
}
int l_buffer_change_epoch(lua_State *L) {
    lua_pushinteger(L, GetEditor(L)->ChangeEpoch());
    return 1;
}
int l_buffer_save_epoch(lua_State *L) {
    lua_pushinteger(L, GetEditor(L)->SaveEpoch());
    return 1;
}
// mep.now(): wall-clock seconds since program start (see Editor::Now()
// for why this exists instead of relying on Lua's os.clock(), which is
// CPU time).
int l_now(lua_State *L) {
    lua_pushnumber(L, GetEditor(L)->Now());
    return 1;
}

// mep.cpu_count(): the machine's hardware threads (at least 1), for sizing
// how many background jobs a feature runs at once (kBuiltinOrgLatex's
// TeX compile cap).
/**
 * @brief Implements mep.cpu_count(): the number of hardware threads, at least 1.
 * @param L Lua state.
 * @return Number of values pushed (1).
 */
int l_cpu_count(lua_State *L) {
    lua_pushinteger(L, static_cast<lua_Integer>(std::max(1U, std::thread::hardware_concurrency())));
    return 1;
}

// mep.clock(): a monotonic clock in seconds, read when called. mep.now()
// is the frame's own timestamp (fixed for the whole frame), so it cannot
// time anything that runs inside one; this is what a benchmark or a
// profiling script measures a call with.
/**
 * @brief Implements mep.clock(): monotonic seconds, read at the call (unlike mep.now(), which is fixed per frame).
 * @param L Lua state.
 * @return Number of values pushed (1).
 */
int l_clock(lua_State *L) {
    const auto t = std::chrono::steady_clock::now().time_since_epoch();
    lua_pushnumber(L, std::chrono::duration<double>(t).count());
    return 1;
}

// mep.hook_profile(on): start (true; resets) or stop timing every frame hook.
// mep.hook_stats() -> array of {where=, calls=, total_ms=, max_ms=}, the
// costliest first (LuaEnv::HookWhere says what `where` names).
int l_hook_profile(lua_State *L) {
    GetLuaEnv(L)->SetHookProfiling(lua_toboolean(L, 1) != 0);
    return 0;
}

int l_hook_stats(lua_State *L) {
    std::vector<std::pair<std::string, LuaEnv::HookStat>> rows(GetLuaEnv(L)->HookStats().begin(),
                                                               GetLuaEnv(L)->HookStats().end());
    std::sort(rows.begin(), rows.end(), [](const auto &a, const auto &b) { return a.second.total_ms > b.second.total_ms; });
    lua_createtable(L, static_cast<int>(rows.size()), 0);
    for (size_t i = 0; i < rows.size(); i++) {
        lua_createtable(L, 0, 4);
        lua_pushlstring(L, rows[i].first.data(), rows[i].first.size());
        lua_setfield(L, -2, "where");
        lua_pushinteger(L, static_cast<lua_Integer>(rows[i].second.calls));
        lua_setfield(L, -2, "calls");
        lua_pushnumber(L, rows[i].second.total_ms);
        lua_setfield(L, -2, "total_ms");
        lua_pushnumber(L, rows[i].second.max_ms);
        lua_setfield(L, -2, "max_ms");
        lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
    }
    return 1;
}

// mep.frame_stats(): {work=, hooks=, draw=, swap=, frames=} for the last
// complete frame, in ms (Editor::FrameStats) -- the benchmark harness's view
// of what a frame cost, independent of vsync and idle throttling.
int l_frame_stats(lua_State *L) {
    const Editor::FrameStats &s = GetEditor(L)->LastFrameStats();
    lua_createtable(L, 0, 5);
    lua_pushnumber(L, s.work_ms);
    lua_setfield(L, -2, "work");
    lua_pushnumber(L, s.hooks_ms);
    lua_setfield(L, -2, "hooks");
    lua_pushnumber(L, s.draw_ms);
    lua_setfield(L, -2, "draw");
    lua_pushnumber(L, s.swap_ms);
    lua_setfield(L, -2, "swap");
    lua_pushinteger(L, static_cast<lua_Integer>(s.frames));
    lua_setfield(L, -2, "frames");
    return 1;
}

// mep.set_statusline(fn): fn(), called each frame, returns an array of
// {text=, hl=} segments replacing the built-in status line (Phase 11).
int l_set_statusline(lua_State *L) {
    luaL_checktype(L, 1, LUA_TFUNCTION);
    lua_pushvalue(L, 1);
    int ref = luaL_ref(L, LUA_REGISTRYINDEX);
    GetEditor(L)->SetStatuslineRef(ref);
    return 0;
}

// mep.set_winbar_click(fn): fn(dir_path), called when a directory segment of
// the per-pane header's path breadcrumb (mep's winbar equivalent) is
// clicked (Phase 11 click-dispatch gap). kBuiltinPickerSources wires this to
// mep.winbar_navigate by default.
int l_set_winbar_click(lua_State *L) {
    luaL_checktype(L, 1, LUA_TFUNCTION);
    lua_pushvalue(L, 1);
    int ref = luaL_ref(L, LUA_REGISTRYINDEX);
    GetEditor(L)->SetWinbarClickRef(ref);
    return 0;
}

// mep.set_leader(key): single-char string, the whichkey trigger (Phase 11).
int l_set_leader(lua_State *L) {
    const char *key = luaL_checkstring(L, 1);
    if (key[0] != '\0') GetEditor(L)->SetLeaderKey(key[0]);
    return 0;
}

// mep.leader_map(sequence, description, fn[, icon[, icon_hl]]): binds a key
// sequence typed after the leader (e.g. mep.leader_map('ff', 'Find files',
// mep.find_files)). `icon` is an optional Nerd Font codepoint and `icon_hl`
// names its optional highlight group in the which-key popup.
int l_leader_map(lua_State *L) {
    const char *sequence = luaL_checkstring(L, 1);
    const char *description = luaL_checkstring(L, 2);
    luaL_checktype(L, 3, LUA_TFUNCTION);
    lua_pushvalue(L, 3);
    int ref = luaL_ref(L, LUA_REGISTRYINDEX);
    int icon = lua_isnoneornil(L, 4) ? 0 : static_cast<int>(luaL_checkinteger(L, 4));
    const char *icon_hl = lua_isnoneornil(L, 5) ? "" : luaL_checkstring(L, 5);
    GetEditor(L)->RegisterWhichKey(sequence, description, ref, icon, icon_hl);
    return 0;
}

// mep.leader_group(prefix, label[, icon[, icon_hl]]): names a group of leader.map bindings
// sharing `prefix` (e.g. mep.leader_group('o', 'org')) so the whichkey
// popup shows one collapsed, optionally icon-decorated row instead of every
// leaf under it. `icon`, when supplied, is a Nerd Font codepoint; `icon_hl`
// optionally names the highlight group used to color it.
int l_leader_group(lua_State *L) {
    const char *prefix = luaL_checkstring(L, 1);
    const char *label = luaL_checkstring(L, 2);
    int icon = lua_isnoneornil(L, 3) ? 0 : static_cast<int>(luaL_checkinteger(L, 3));
    const char *icon_hl = lua_isnoneornil(L, 4) ? "" : luaL_checkstring(L, 4);
    GetEditor(L)->RegisterWhichKeyGroup(prefix, label, icon, icon_hl);
    return 0;
}

// mep.icon_for_file(name) -> a short ASCII glyph (Phase 10).
int l_icon_for_file(lua_State *L) {
    const char *name = luaL_checkstring(L, 1);
    lua_pushstring(L, IconForFilename(name).c_str());
    return 1;
}

// mep.hl_for_file(name) -> a highlight-group name for coloring by file type.
int l_hl_for_file(lua_State *L) {
    const char *name = luaL_checkstring(L, 1);
    lua_pushstring(L, HlGroupForFilename(name).c_str());
    return 1;
}

// mep.fuzzy_score(str, query) -> score (-1 if no match), positions (1-indexed array).
int l_fuzzy_score(lua_State *L) {
    const char *str = luaL_checkstring(L, 1);
    const char *query = luaL_checkstring(L, 2);
    std::vector<int> positions;
    int score = FuzzyScore(str, query, &positions);
    lua_pushinteger(L, score);
    lua_newtable(L);
    for (size_t i = 0; i < positions.size(); i++) {
        lua_pushinteger(L, positions[i] + 1);
        lua_rawseti(L, -2, static_cast<int>(i) + 1);
    }
    return 2;
}

// Replaces Lua's default print() so `:lua print(...)` and init.lua output
// show up in the editor (status line) as well as on stdout.
int l_print(lua_State *L) {
    int n = lua_gettop(L);
    std::string out;
    for (int i = 1; i <= n; i++) {
        size_t len = 0;
        const char *s = luaL_tolstring(L, i, &len);
        if (i > 1) out += "\t";
        out.append(s, len);
        lua_pop(L, 1);
    }
    std::fprintf(stdout, "%s\n", out.c_str());
    Editor *ed = GetEditor(L);
    if (ed) ed->SetStatusMessage(out);
    return 0;
}

// --- In-pane 3D modeler (MODEL3D.md) -- unlike the raster image editor
// (which has no mep.* surface at all, only UI automation), the modeler
// gets a real Lua API so a scene can be built/queried/saved without any
// mouse/keyboard automation -- see MEP_AGENT_API.md's "in-pane 3D modeler"
// section. Every l_model_* function below is a thin wrapper around one
// Editor::Model3D* method, matching the rest of this file's convention;
// each has a matching agent_rpc.cpp `model.*` method (thin RPC wrapper
// around the same Editor:: method) and mcp_bridge.cpp `mep_model_*` tool.

// Reads an {x=,y=,z=} table field into *out, leaving *out untouched if the
// field is absent (any component defaults to 0 if the sub-table omits it).
// Shared by every l_model_* function taking a position/rotation/scale/
// target argument.
/**
 * @brief Reads an optional {x=,y=,z=} table field into a Vec3f.
 * @param L Lua state.
 * @param idx Stack index of the table containing the field.
 * @param name Field name to read.
 * @param out Receives the parsed vector; untouched if the field is absent.
 * @return True if the field was present (a table).
 */
bool ReadVec3Field(lua_State *L, int idx, const char *name, Vec3f *out) {
    lua_getfield(L, idx, name);
    bool present = lua_istable(L, -1);
    if (present) {
        lua_getfield(L, -1, "x");
        out->x = static_cast<float>(luaL_optnumber(L, -1, 0));
        lua_pop(L, 1);
        lua_getfield(L, -1, "y");
        out->y = static_cast<float>(luaL_optnumber(L, -1, 0));
        lua_pop(L, 1);
        lua_getfield(L, -1, "z");
        out->z = static_cast<float>(luaL_optnumber(L, -1, 0));
        lua_pop(L, 1);
    }
    lua_pop(L, 1);
    return present;
}

/**
 * @brief Pushes a Vec3f as an {x=,y=,z=} Lua table.
 * @param L Lua state.
 * @param v The vector to push.
 */
void PushVec3(lua_State *L, const Vec3f &v) {
    lua_newtable(L);
    lua_pushnumber(L, static_cast<lua_Number>(v.x));
    lua_setfield(L, -2, "x");
    lua_pushnumber(L, static_cast<lua_Number>(v.y));
    lua_setfield(L, -2, "y");
    lua_pushnumber(L, static_cast<lua_Number>(v.z));
    lua_setfield(L, -2, "z");
}

/**
 * @brief Maps a primitive-kind name ("cube"/"sphere"/"cylinder"/"cone"/"plane"/"torus"/"wedge",
 * case-insensitive) to a PrimitiveKind.
 * @param name The primitive kind name.
 * @return The matching PrimitiveKind, or PrimitiveKind::None if unrecognized.
 */
PrimitiveKind ParsePrimitiveKindName(const std::string &name) {
    std::string s = name;
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return std::tolower(c); });
    if (s == "cube") return PrimitiveKind::Cube;
    if (s == "sphere") return PrimitiveKind::Sphere;
    if (s == "cylinder") return PrimitiveKind::Cylinder;
    if (s == "cone") return PrimitiveKind::Cone;
    if (s == "plane") return PrimitiveKind::Plane;
    if (s == "torus") return PrimitiveKind::Torus;
    if (s == "wedge") return PrimitiveKind::Wedge;
    return PrimitiveKind::None;
}

/**
 * @brief Pushes one Object3D as a Lua table (id, name, kind, visible, position/rotation/scale,
 * color, tri_count).
 * @param L Lua state.
 * @param scene The scene the object belongs to (for its mesh's triangle count).
 * @param obj The object to push.
 */
void PushObject3DTable(lua_State *L, const Scene &scene, const Object3D &obj) {
    lua_newtable(L);
    lua_pushinteger(L, obj.id);
    lua_setfield(L, -2, "id");
    lua_pushstring(L, obj.name.c_str());
    lua_setfield(L, -2, "name");
    lua_pushboolean(L, obj.visible);
    lua_setfield(L, -2, "visible");
    PushVec3(L, obj.position);
    lua_setfield(L, -2, "position");
    PushVec3(L, obj.rotation_deg);
    lua_setfield(L, -2, "rotation");
    PushVec3(L, obj.scale);
    lua_setfield(L, -2, "scale");
    lua_newtable(L);
    lua_pushnumber(L, static_cast<lua_Number>(obj.color.r));
    lua_setfield(L, -2, "r");
    lua_pushnumber(L, static_cast<lua_Number>(obj.color.g));
    lua_setfield(L, -2, "g");
    lua_pushnumber(L, static_cast<lua_Number>(obj.color.b));
    lua_setfield(L, -2, "b");
    lua_pushnumber(L, static_cast<lua_Number>(obj.color.a));
    lua_setfield(L, -2, "a");
    lua_setfield(L, -2, "color");
    int tri_count = (obj.mesh_index >= 0 && obj.mesh_index < static_cast<int>(scene.meshes.size()))
                        ? scene.meshes[static_cast<size_t>(obj.mesh_index)].TriangleCount()
                        : 0;
    lua_pushinteger(L, tri_count);
    lua_setfield(L, -2, "tri_count");
}

// mep.model_new() -> buffer_id. Creates a fresh, empty 3D-modeler scene
// (no source file) and switches to it -- the "build from scratch" entry
// point, since every other way into Mode::Model3D goes through importing
// an existing file.
int l_model_new(lua_State *L) {
    lua_pushinteger(L, GetEditor(L)->NewModel3DScene());
    return 1;
}

// mep.model_list_objects(buffer_id) -> array of object tables (see PushObject3DTable).
int l_model_list_objects(lua_State *L) {
    int buffer_id = static_cast<int>(luaL_checkinteger(L, 1));
    const Model3DSession *sess = GetEditor(L)->GetModel3D(buffer_id);
    if (!sess) return luaL_error(L, "not a 3D-modeler buffer: %d", buffer_id);
    lua_newtable(L);
    int i = 1;
    for (const Object3D &obj : sess->scene.objects) {
        PushObject3DTable(L, sess->scene, obj);
        lua_rawseti(L, -2, i++);
    }
    return 1;
}

// mep.model_scene_stats(buffer_id) -> {object_count=, triangle_count=}.
int l_model_scene_stats(lua_State *L) {
    int buffer_id = static_cast<int>(luaL_checkinteger(L, 1));
    const Model3DSession *sess = GetEditor(L)->GetModel3D(buffer_id);
    if (!sess) return luaL_error(L, "not a 3D-modeler buffer: %d", buffer_id);
    lua_newtable(L);
    lua_pushinteger(L, static_cast<lua_Integer>(sess->scene.objects.size()));
    lua_setfield(L, -2, "object_count");
    lua_pushinteger(L, sess->scene.TotalTriangleCount());
    lua_setfield(L, -2, "triangle_count");
    return 1;
}

// mep.model_primitive_info([kind]) -> table. With no `kind`, returns
// {cube={pivot=,dimensions=}, sphere={...}, ...} for every primitive kind;
// with `kind`, returns just that one kind's {pivot=,dimensions=} table.
// No buffer_id -- this is static reference data, not scene state (MODEL3D.md
// Phase 1.5's "not queryable at runtime" gap, closed here).
int l_model_primitive_info(lua_State *L) {
    static const struct {
        const char *name;
        PrimitiveKind kind;
    } kAll[] = {{"cube", PrimitiveKind::Cube},     {"sphere", PrimitiveKind::Sphere}, {"cylinder", PrimitiveKind::Cylinder},
                {"cone", PrimitiveKind::Cone},      {"plane", PrimitiveKind::Plane},   {"torus", PrimitiveKind::Torus},
                {"wedge", PrimitiveKind::Wedge}};
    auto PushInfo = [L](PrimitiveKind kind) {
        std::string pivot, dimensions;
        DescribePrimitiveKind(kind, &pivot, &dimensions);
        lua_newtable(L);
        lua_pushstring(L, pivot.c_str());
        lua_setfield(L, -2, "pivot");
        lua_pushstring(L, dimensions.c_str());
        lua_setfield(L, -2, "dimensions");
    };
    if (lua_gettop(L) >= 1 && !lua_isnil(L, 1)) {
        std::string kind_name = luaL_checkstring(L, 1);
        PrimitiveKind kind = ParsePrimitiveKindName(kind_name);
        if (kind == PrimitiveKind::None) return luaL_error(L, "unknown primitive kind: %s", kind_name.c_str());
        PushInfo(kind);
        return 1;
    }
    lua_newtable(L);
    for (const auto &entry : kAll) {
        PushInfo(entry.kind);
        lua_setfield(L, -2, entry.name);
    }
    return 1;
}

// --- The 2D sketcher (plans/CAD_FEM_PLAN.md Part D) --------------------
//
// One function per Editor::CadSketch* method, with the same names and the
// same arguments. The sketcher's own key handling calls those same
// methods, so a sketch built by a script and one built by hand go through
// the same code -- which is what the plan means by the interactive tool
// having no logic of its own.

// Reads a Lua array of integers into a vector. Missing or nil is empty,
// which is what most constraints want for the argument list they do not use.
std::vector<int> ReadIdArray(lua_State *L, int index) {
    std::vector<int> ids;
    if (!lua_istable(L, index)) return ids;
    const lua_Integer count = static_cast<lua_Integer>(lua_rawlen(L, index));
    for (lua_Integer i = 1; i <= count; ++i) {
        lua_rawgeti(L, index, i);
        ids.push_back(static_cast<int>(lua_tointeger(L, -1)));
        lua_pop(L, 1);
    }
    return ids;
}

const CadSketchSession *RequireSketch(lua_State *L, int buffer_id) {
    const CadSketchSession *sess = GetEditor(L)->GetCadSketch(buffer_id);
    if (sess == nullptr) luaL_error(L, "not a sketch buffer: %d", buffer_id);
    return sess;
}

// mep.sketch_new() -> buffer_id.
// --- Part F.5: the CAD part pane ---------------------------------------
//
// One function per Editor::Cad* method, and nothing that is not one.
// Same rule as the sketcher's bindings above: a part built from Lua and
// one built by hand go through exactly the same code.

// mep.cad_new() -> buffer_id.
int l_cad_new(lua_State *L) {
    lua_pushinteger(L, GetEditor(L)->NewCad());
    return 1;
}

// mep.cad_open(path) -> ok.
int l_cad_open(lua_State *L) {
    lua_pushboolean(L, GetEditor(L)->OpenCadInPlace(luaL_checkstring(L, 1)) ? 1 : 0);
    return 1;
}

// mep.cad_save(buffer_id, path) -> ok.
int l_cad_save(lua_State *L) {
    lua_pushboolean(L, GetEditor(L)->SaveCad(static_cast<int>(luaL_checkinteger(L, 1)),
                                             luaL_checkstring(L, 2))
                           ? 1
                           : 0);
    return 1;
}

// mep.cad_rebuild(buffer_id) -> ok.
int l_cad_rebuild(lua_State *L) {
    lua_pushboolean(L, GetEditor(L)->CadRebuild(static_cast<int>(luaL_checkinteger(L, 1))) ? 1 : 0);
    return 1;
}

// mep.cad_add_sketch(buffer_id, sketch_buffer_id[, name]) -> feature_id.
int l_cad_add_sketch(lua_State *L) {
    lua_pushinteger(L, GetEditor(L)->CadAddSketchFrom(static_cast<int>(luaL_checkinteger(L, 1)),
                                                      static_cast<int>(luaL_checkinteger(L, 2)),
                                                      luaL_optstring(L, 3, "sketch")));
    return 1;
}

// mep.cad_add_extrude(buffer_id, sketch_feature, distance[, combine[, name]]) -> feature_id.
int l_cad_add_extrude(lua_State *L) {
    lua_pushinteger(L, GetEditor(L)->CadAddExtrude(static_cast<int>(luaL_checkinteger(L, 1)),
                                                   static_cast<int>(luaL_checkinteger(L, 2)),
                                                   luaL_checknumber(L, 3), luaL_optstring(L, 4, "new"),
                                                   luaL_optstring(L, 5, "extrude")));
    return 1;
}

// mep.cad_add_revolve(buffer_id, sketch_feature, axis_entity, angle[, combine[, name]]) -> feature_id.
int l_cad_add_revolve(lua_State *L) {
    lua_pushinteger(L, GetEditor(L)->CadAddRevolve(static_cast<int>(luaL_checkinteger(L, 1)),
                                                   static_cast<int>(luaL_checkinteger(L, 2)),
                                                   static_cast<int>(luaL_checkinteger(L, 3)),
                                                   luaL_checknumber(L, 4), luaL_optstring(L, 5, "new"),
                                                   luaL_optstring(L, 6, "revolve")));
    return 1;
}

// mep.cad_set(buffer_id, feature_id, field, value) -> ok.
int l_cad_set(lua_State *L) {
    lua_pushboolean(L, GetEditor(L)->CadSetFeatureNumber(static_cast<int>(luaL_checkinteger(L, 1)),
                                                         static_cast<int>(luaL_checkinteger(L, 2)),
                                                         luaL_checkstring(L, 3), luaL_checknumber(L, 4))
                           ? 1
                           : 0);
    return 1;
}

// mep.cad_suppress(buffer_id, feature_id, suppressed) -> ok.
int l_cad_suppress(lua_State *L) {
    lua_pushboolean(L, GetEditor(L)->CadSuppressFeature(static_cast<int>(luaL_checkinteger(L, 1)),
                                                        static_cast<int>(luaL_checkinteger(L, 2)),
                                                        lua_toboolean(L, 3) != 0)
                           ? 1
                           : 0);
    return 1;
}

// mep.cad_remove(buffer_id, feature_id) -> ok.
int l_cad_remove(lua_State *L) {
    lua_pushboolean(L, GetEditor(L)->CadRemoveFeature(static_cast<int>(luaL_checkinteger(L, 1)),
                                                      static_cast<int>(luaL_checkinteger(L, 2)))
                           ? 1
                           : 0);
    return 1;
}

// mep.cad_select(buffer_id, feature_id) -> ok.
int l_cad_select(lua_State *L) {
    lua_pushboolean(L, GetEditor(L)->CadSelectFeature(static_cast<int>(luaL_checkinteger(L, 1)),
                                                      static_cast<int>(luaL_checkinteger(L, 2)))
                           ? 1
                           : 0);
    return 1;
}

// mep.cad_export(buffer_id, format, path) -> ok.
int l_cad_export(lua_State *L) {
    lua_pushboolean(L, GetEditor(L)->CadExport(static_cast<int>(luaL_checkinteger(L, 1)),
                                               luaL_checkstring(L, 2), luaL_checkstring(L, 3))
                           ? 1
                           : 0);
    return 1;
}

// mep.cad_view(buffer_id, view) -- shaded, wireframe or drawing.
int l_cad_view(lua_State *L) {
    GetEditor(L)->CadSetView(static_cast<int>(luaL_checkinteger(L, 1)), luaL_checkstring(L, 2));
    return 0;
}

// Defined further down, beside the generated part.*/fem.* bindings.
cadfem::Session &LuaCadFemSession();

// --- The viewer (plans/CAD_FEM_PLAN.md Part L) ---------------------------
//
// Every one of these takes the viewer's buffer id *last* and optional,
// because a bound script never chose one: the viewer a script is running
// for is the viewer its calls belong to. The friendlier `view.part{...}`
// form is Lua built on top of these (kBuiltinViewer), not a second C
// surface -- one place for a thing to go wrong is better than two.

// The viewer a script is currently running for, or the current pane's.
int ViewerBufferFor(lua_State *L, int index) {
    Editor *editor = GetEditor(L);
    if (!lua_isnoneornil(L, index)) return static_cast<int>(luaL_checkinteger(L, index));
    const int running = editor->ViewerRunningBuffer();
    if (running >= 0) return running;
    return editor->CurrentBufferId();
}

// mep.view_new() -> buffer_id.
int l_view_new(lua_State *L) {
    lua_pushinteger(L, GetEditor(L)->NewViewer());
    return 1;
}

// mep.view_current([buffer_id]) -> buffer_id or nil.
int l_view_current(lua_State *L) {
    const int buffer_id = ViewerBufferFor(L, 1);
    if (GetEditor(L)->GetViewer(buffer_id) == nullptr) {
        lua_pushnil(L);
        return 1;
    }
    lua_pushinteger(L, buffer_id);
    return 1;
}

// mep.view_clear([buffer_id]).
int l_view_clear(lua_State *L) {
    GetEditor(L)->ViewerClear(ViewerBufferFor(L, 1));
    return 0;
}

// mep.view_time_range(from, to, [buffer_id]).
int l_view_time_range(lua_State *L) {
    const double from = luaL_checknumber(L, 1);
    const double to = luaL_checknumber(L, 2);
    GetEditor(L)->ViewerSetTimeRange(ViewerBufferFor(L, 3), from, to);
    return 0;
}

// mep.view_time([t], [buffer_id]) -> t. With no argument it reads.
int l_view_time(lua_State *L) {
    Editor *editor = GetEditor(L);
    const int buffer_id = ViewerBufferFor(L, 2);
    if (!lua_isnoneornil(L, 1)) editor->ViewerSetTime(buffer_id, luaL_checknumber(L, 1));
    const ViewerSession *sess = editor->GetViewer(buffer_id);
    lua_pushnumber(L, sess != nullptr ? sess->time : 0.0);
    return 1;
}

// mep.view_play(playing, [buffer_id]).
int l_view_play(lua_State *L) {
    const bool playing = lua_toboolean(L, 1) != 0;
    GetEditor(L)->ViewerPlay(ViewerBufferFor(L, 2), playing);
    return 0;
}

// mep.view_on_frame(fn, [buffer_id]).
//
// THE ONE CALL ON THIS SURFACE THAT IS LUA-ONLY, and the reason is that
// it takes a *function*. A function is not a JSON value, so it cannot
// cross the agent socket or an MCP tool call, and pretending otherwise
// -- by taking a string of Lua to compile, say -- would be a worse API
// than admitting the asymmetry. Everything else a script does to a
// viewer is on the RPC surface too.
int l_view_on_frame(lua_State *L) {
    Editor *editor = GetEditor(L);
    const int buffer_id = ViewerBufferFor(L, 2);
    ViewerSession *sess = editor->GetViewerMutable(buffer_id);
    if (sess == nullptr) {
        lua_pushnil(L);
        lua_pushstring(L, "this buffer is not a viewer");
        return 2;
    }
    luaL_checktype(L, 1, LUA_TFUNCTION);
    lua_pushvalue(L, 1);
    sess->on_frame_ref = luaL_ref(L, LUA_REGISTRYINDEX);
    lua_pushboolean(L, 1);
    return 1;
}

// mep.view_camera({yaw=, pitch=, distance=, target={x,y,z}}, [buffer_id]).
int l_view_camera(lua_State *L) {
    Editor *editor = GetEditor(L);
    const int buffer_id = ViewerBufferFor(L, 2);
    ViewerSession *sess = editor->GetViewerMutable(buffer_id);
    if (sess == nullptr) return 0;
    luaL_checktype(L, 1, LUA_TTABLE);
    lua_getfield(L, 1, "yaw");
    if (!lua_isnil(L, -1)) sess->camera_yaw = static_cast<float>(lua_tonumber(L, -1));
    lua_pop(L, 1);
    lua_getfield(L, 1, "pitch");
    if (!lua_isnil(L, -1)) {
        sess->camera_pitch = std::clamp(static_cast<float>(lua_tonumber(L, -1)), -89.0f, 89.0f);
    }
    lua_pop(L, 1);
    lua_getfield(L, 1, "distance");
    if (!lua_isnil(L, -1)) {
        sess->camera_distance = static_cast<float>(lua_tonumber(L, -1));
        sess->camera_distance_pinned = true;
    }
    lua_pop(L, 1);
    lua_getfield(L, 1, "target");
    if (lua_istable(L, -1)) {
        float xyz[3] = {sess->camera_target.x, sess->camera_target.y, sess->camera_target.z};
        for (int i = 0; i < 3; ++i) {
            lua_rawgeti(L, -1, i + 1);
            if (!lua_isnil(L, -1)) xyz[static_cast<std::size_t>(i)] = static_cast<float>(lua_tonumber(L, -1));
            lua_pop(L, 1);
        }
        sess->camera_target = Vec3f{xyz[0], xyz[1], xyz[2]};
        sess->camera_target_pinned = true;
    }
    lua_pop(L, 1);
    return 0;
}

// mep.view_frame_all([buffer_id]).
int l_view_frame_all(lua_State *L) {
    GetEditor(L)->ViewerFrameAll(ViewerBufferFor(L, 1));
    return 0;
}

// mep.view_caption(text, [buffer_id]).
int l_view_caption(lua_State *L) {
    const char *text = luaL_checkstring(L, 1);
    if (view::Scene *scene = GetEditor(L)->ViewerScene(ViewerBufferFor(L, 2)); scene != nullptr) {
        scene->caption = text;
    }
    return 0;
}

// --- Scene builders ------------------------------------------------------

std::array<unsigned char, 4> LuaColorAt(lua_State *L, int index,
                                        std::array<unsigned char, 4> fallback) {
    if (!lua_istable(L, index)) return fallback;
    for (int i = 0; i < 4; ++i) {
        lua_rawgeti(L, index, i + 1);
        if (!lua_isnil(L, -1)) {
            fallback[static_cast<std::size_t>(i)] =
                static_cast<unsigned char>(std::clamp(lua_tonumber(L, -1), 0.0, 255.0));
        }
        lua_pop(L, 1);
    }
    return fallback;
}

std::array<unsigned char, 4> LuaColorField(lua_State *L, int table, const char *name,
                                           std::array<unsigned char, 4> fallback) {
    lua_getfield(L, table, name);
    const std::array<unsigned char, 4> out = LuaColorAt(L, lua_gettop(L), fallback);
    lua_pop(L, 1);
    return out;
}

double LuaNumberField(lua_State *L, int table, const char *name, double fallback) {
    lua_getfield(L, table, name);
    if (!lua_isnil(L, -1)) fallback = lua_tonumber(L, -1);
    lua_pop(L, 1);
    return fallback;
}

bool LuaBoolField(lua_State *L, int table, const char *name, bool fallback) {
    lua_getfield(L, table, name);
    if (!lua_isnil(L, -1)) fallback = lua_toboolean(L, -1) != 0;
    lua_pop(L, 1);
    return fallback;
}

std::string LuaTextField(lua_State *L, int table, const char *name, const std::string &fallback) {
    lua_getfield(L, table, name);
    std::string out = fallback;
    if (lua_isstring(L, -1) != 0) out = lua_tostring(L, -1);
    lua_pop(L, 1);
    return out;
}

cad::Vec3d LuaPointAt(lua_State *L, int index) {
    if (!lua_istable(L, index)) return cad::Vec3d{0, 0, 0};
    double xyz[3] = {0, 0, 0};
    for (int i = 0; i < 3; ++i) {
        lua_rawgeti(L, index, i + 1);
        if (!lua_isnil(L, -1)) xyz[static_cast<std::size_t>(i)] = lua_tonumber(L, -1);
        lua_pop(L, 1);
    }
    return cad::Vec3d{xyz[0], xyz[1], xyz[2]};
}

// mep.view_add_part({document=, body=, color=, facets=, name=}, [buffer_id]).
int l_view_add_part(lua_State *L) {
    Editor *editor = GetEditor(L);
    luaL_checktype(L, 1, LUA_TTABLE);
    const int buffer_id = ViewerBufferFor(L, 2);
    view::Scene *scene = editor->ViewerScene(buffer_id);
    if (scene == nullptr) {
        lua_pushnil(L);
        lua_pushstring(L, "this buffer is not a viewer");
        return 2;
    }
    const int document = static_cast<int>(LuaNumberField(L, 1, "document", -1.0));
    const cad::EntityId body = static_cast<cad::EntityId>(LuaNumberField(L, 1, "body", 0.0));
    const cad::Model *model = LuaCadFemSession().LookUpDocument(document);
    if (model == nullptr) {
        lua_pushnil(L);
        lua_pushstring(L, "no such document");
        return 2;
    }
    view::PartOptions options;
    options.color = LuaColorField(L, 1, "color", options.color);
    options.chord_tolerance = LuaNumberField(L, 1, "tolerance", 0.0);
    options.facets = LuaBoolField(L, 1, "facets", false);
    options.name = LuaTextField(L, 1, "name", "");
    std::string error;
    if (!view::AddPart(scene, *model, body, options, &error)) {
        lua_pushnil(L);
        lua_pushlstring(L, error.data(), error.size());
        return 2;
    }
    editor->ViewerSceneChanged(buffer_id);
    lua_pushboolean(L, 1);
    return 1;
}

// mep.view_add_result({result=, field=, scale=, undeformed=, strength=, name=}, [buffer_id]).
int l_view_add_result(lua_State *L) {
    Editor *editor = GetEditor(L);
    luaL_checktype(L, 1, LUA_TTABLE);
    const int buffer_id = ViewerBufferFor(L, 2);
    view::Scene *scene = editor->ViewerScene(buffer_id);
    if (scene == nullptr) {
        lua_pushnil(L);
        lua_pushstring(L, "this buffer is not a viewer");
        return 2;
    }
    cadfem::Session::ResultView held;
    const int handle = static_cast<int>(LuaNumberField(L, 1, "result", -1.0));
    if (!LuaCadFemSession().LookUpResult(handle, &held)) {
        lua_pushnil(L);
        lua_pushstring(L, "no such result");
        return 2;
    }
    if (held.has_modes) {
        lua_pushnil(L);
        lua_pushstring(L, "that is a modal result; view_add_mode draws one of its modes");
        return 2;
    }
    view::ResultOptions options;
    bool known = false;
    options.field = cadfem::FieldByName(LuaTextField(L, 1, "field", "von_mises"), &known);
    if (!known) {
        lua_pushnil(L);
        lua_pushstring(L, "no field by that name");
        return 2;
    }
    options.strength = LuaNumberField(L, 1, "strength", 250e6);
    options.name = LuaTextField(L, 1, "name", "");
    options.render.undeformed = LuaBoolField(L, 1, "undeformed", false);
    lua_getfield(L, 1, "scale");
    if (!lua_isnil(L, -1)) {
        options.render.auto_scale = false;
        options.render.displacement_scale = lua_tonumber(L, -1);
    }
    lua_pop(L, 1);
    options.render.auto_scale_fraction = LuaNumberField(L, 1, "amplitude", 0.08);
    std::string error;
    if (!view::AddResult(scene, *held.model, held.statics->displacement, held.statics->stress,
                         options, &error)) {
        lua_pushnil(L);
        lua_pushlstring(L, error.data(), error.size());
        return 2;
    }
    editor->ViewerSceneChanged(buffer_id);
    lua_pushboolean(L, 1);
    return 1;
}

// mep.view_add_mode({result=, mode=, phase=, amplitude=, name=}, [buffer_id]).
int l_view_add_mode(lua_State *L) {
    Editor *editor = GetEditor(L);
    luaL_checktype(L, 1, LUA_TTABLE);
    const int buffer_id = ViewerBufferFor(L, 2);
    view::Scene *scene = editor->ViewerScene(buffer_id);
    if (scene == nullptr) {
        lua_pushnil(L);
        lua_pushstring(L, "this buffer is not a viewer");
        return 2;
    }
    cadfem::Session::ResultView held;
    const int handle = static_cast<int>(LuaNumberField(L, 1, "result", -1.0));
    if (!LuaCadFemSession().LookUpResult(handle, &held) || !held.has_modes) {
        lua_pushnil(L);
        lua_pushstring(L, "no such modal result");
        return 2;
    }
    const int mode = static_cast<int>(LuaNumberField(L, 1, "mode", 0.0));
    const double phase = LuaNumberField(L, 1, "phase", 0.0);
    const double amplitude = LuaNumberField(L, 1, "amplitude", 0.08);
    std::string error;
    if (!view::AddMode(scene, *held.model, *held.modes, mode, phase, amplitude,
                       fem::RenderOptions{}, LuaTextField(L, 1, "name", ""), &error)) {
        lua_pushnil(L);
        lua_pushlstring(L, error.data(), error.size());
        return 2;
    }
    editor->ViewerSceneChanged(buffer_id);
    lua_pushboolean(L, 1);
    return 1;
}

// mep.view_add_mesh({positions=, indices=, lines=, colors=, color=, name=}, [buffer_id]).
int l_view_add_mesh(lua_State *L) {
    Editor *editor = GetEditor(L);
    luaL_checktype(L, 1, LUA_TTABLE);
    const int buffer_id = ViewerBufferFor(L, 2);
    view::Scene *scene = editor->ViewerScene(buffer_id);
    if (scene == nullptr) {
        lua_pushnil(L);
        lua_pushstring(L, "this buffer is not a viewer");
        return 2;
    }
    view::RawMesh raw;
    auto read_numbers = [&](const char *name, std::vector<double> *into) {
        lua_getfield(L, 1, name);
        if (lua_istable(L, -1)) {
            const lua_Integer count = luaL_len(L, -1);
            into->reserve(static_cast<std::size_t>(count));
            for (lua_Integer i = 1; i <= count; ++i) {
                lua_rawgeti(L, -1, i);
                into->push_back(lua_tonumber(L, -1));
                lua_pop(L, 1);
            }
        }
        lua_pop(L, 1);
    };
    auto read_ints = [&](const char *name, std::vector<int> *into) {
        std::vector<double> numbers;
        read_numbers(name, &numbers);
        into->reserve(numbers.size());
        // ONE-BASED IN LUA, ZERO-BASED HERE. A script written in Lua
        // indexes its own positions from one, and silently taking them
        // as zero-based would draw a mesh that is subtly wrong -- every
        // triangle shifted by one vertex -- rather than failing.
        for (const double v : numbers) into->push_back(static_cast<int>(v) - 1);
    };
    read_numbers("positions", &raw.positions);
    read_ints("indices", &raw.indices);
    read_ints("lines", &raw.line_indices);
    std::vector<double> colors;
    read_numbers("colors", &colors);
    raw.colors.reserve(colors.size());
    for (const double v : colors) {
        raw.colors.push_back(static_cast<unsigned char>(std::clamp(v, 0.0, 255.0)));
    }
    raw.color = LuaColorField(L, 1, "color", raw.color);
    raw.name = LuaTextField(L, 1, "name", "");
    std::string error;
    if (!view::AddMesh(scene, raw, &error)) {
        lua_pushnil(L);
        lua_pushlstring(L, error.data(), error.size());
        return 2;
    }
    editor->ViewerSceneChanged(buffer_id);
    lua_pushboolean(L, 1);
    return 1;
}

// mep.view_add_line({x,y,z}, {x,y,z}, [{r,g,b,a}], [buffer_id]).
int l_view_add_line(lua_State *L) {
    Editor *editor = GetEditor(L);
    const int buffer_id = ViewerBufferFor(L, 4);
    view::Scene *scene = editor->ViewerScene(buffer_id);
    if (scene == nullptr) return 0;
    view::AddLine(scene, LuaPointAt(L, 1), LuaPointAt(L, 2),
                  LuaColorAt(L, 3, {220, 120, 90, 255}));
    editor->ViewerSceneChanged(buffer_id);
    return 0;
}

// mep.view_add_point({x,y,z}, [size], [{r,g,b,a}], [buffer_id]).
int l_view_add_point(lua_State *L) {
    Editor *editor = GetEditor(L);
    const int buffer_id = ViewerBufferFor(L, 4);
    view::Scene *scene = editor->ViewerScene(buffer_id);
    if (scene == nullptr) return 0;
    double size = lua_isnoneornil(L, 2) ? 0.0 : lua_tonumber(L, 2);
    // A size of zero means "work it out": a fiftieth of what is already
    // in the scene, which reads at the zoom that scene is framed at.
    if (!(size > 0.0)) {
        cad::Vec3d low, high;
        if (scene->Bounds(&low, &high)) {
            const cad::Vec3d span = high - low;
            size = std::sqrt(span.Dot(span)) * 0.02;
        }
        if (!(size > 0.0)) size = 0.1;
    }
    view::AddPoint(scene, LuaPointAt(L, 1), size, LuaColorAt(L, 3, {255, 220, 90, 255}));
    editor->ViewerSceneChanged(buffer_id);
    return 0;
}

// mep.view_add_label({x,y,z}, text, [{r,g,b,a}], [buffer_id]).
int l_view_add_label(lua_State *L) {
    Editor *editor = GetEditor(L);
    const int buffer_id = ViewerBufferFor(L, 4);
    view::Scene *scene = editor->ViewerScene(buffer_id);
    if (scene == nullptr) return 0;
    const char *text = luaL_checkstring(L, 2);
    view::AddLabel(scene, LuaPointAt(L, 1), text, LuaColorAt(L, 3, {235, 235, 240, 255}));
    editor->ViewerSceneChanged(buffer_id);
    return 0;
}

// mep.view_info([buffer_id]) -> table.
int l_view_info(lua_State *L) {
    const int buffer_id = ViewerBufferFor(L, 1);
    const ViewerSession *sess = GetEditor(L)->GetViewer(buffer_id);
    if (sess == nullptr) {
        lua_pushnil(L);
        return 1;
    }
    lua_newtable(L);
    lua_pushinteger(L, buffer_id);
    lua_setfield(L, -2, "buffer_id");
    lua_pushinteger(L, static_cast<lua_Integer>(sess->scene.items.size()));
    lua_setfield(L, -2, "items");
    lua_pushinteger(L, sess->scene.TriangleCount());
    lua_setfield(L, -2, "triangles");
    lua_pushnumber(L, sess->time);
    lua_setfield(L, -2, "time");
    lua_pushnumber(L, sess->time_from);
    lua_setfield(L, -2, "time_from");
    lua_pushnumber(L, sess->time_to);
    lua_setfield(L, -2, "time_to");
    lua_pushboolean(L, sess->playing ? 1 : 0);
    lua_setfield(L, -2, "playing");
    lua_pushboolean(L, sess->scene.has_field ? 1 : 0);
    lua_setfield(L, -2, "has_field");
    lua_pushnumber(L, sess->scene.field_min);
    lua_setfield(L, -2, "field_min");
    lua_pushnumber(L, sess->scene.field_max);
    lua_setfield(L, -2, "field_max");
    lua_pushnumber(L, static_cast<double>(sess->camera_yaw));
    lua_setfield(L, -2, "yaw");
    lua_pushnumber(L, static_cast<double>(sess->camera_pitch));
    lua_setfield(L, -2, "pitch");
    lua_pushnumber(L, static_cast<double>(sess->camera_distance));
    lua_setfield(L, -2, "distance");
    lua_pushlstring(L, sess->script_path.data(), sess->script_path.size());
    lua_setfield(L, -2, "script");
    lua_pushlstring(L, sess->message.data(), sess->message.size());
    lua_setfield(L, -2, "message");
    return 1;
}

// mep.cad_orbit(buffer_id, yaw, pitch).
int l_cad_orbit(lua_State *L) {
    GetEditor(L)->CadOrbit(static_cast<int>(luaL_checkinteger(L, 1)),
                           static_cast<float>(luaL_checknumber(L, 2)),
                           static_cast<float>(luaL_checknumber(L, 3)));
    return 0;
}

// mep.cad_zoom(buffer_id, factor).
int l_cad_zoom(lua_State *L) {
    GetEditor(L)->CadZoom(static_cast<int>(luaL_checkinteger(L, 1)),
                          static_cast<float>(luaL_checknumber(L, 2)));
    return 0;
}

// mep.cad_frame_all(buffer_id).
int l_cad_frame_all(lua_State *L) {
    GetEditor(L)->CadFrameAll(static_cast<int>(luaL_checkinteger(L, 1)));
    return 0;
}

// mep.cad_info(buffer_id) -> table.
int l_cad_info(lua_State *L) {
    const int buffer_id = static_cast<int>(luaL_checkinteger(L, 1));
    const CadSession *sess = GetEditor(L)->GetCad(buffer_id);
    if (sess == nullptr) {
        lua_pushnil(L);
        return 1;
    }
    lua_newtable(L);
    lua_pushstring(L, GetEditor(L)->CadSummary(buffer_id).c_str());
    lua_setfield(L, -2, "summary");
    lua_pushnumber(L, sess->volume);
    lua_setfield(L, -2, "volume");
    lua_pushinteger(L, sess->triangle_count);
    lua_setfield(L, -2, "triangles");
    lua_pushboolean(L, sess->from_import ? 1 : 0);
    lua_setfield(L, -2, "imported");
    lua_pushinteger(L, static_cast<lua_Integer>(sess->document.tree.Features().size()));
    lua_setfield(L, -2, "features");
    lua_pushinteger(L, static_cast<lua_Integer>(sess->failed_features.size()));
    lua_setfield(L, -2, "failed");
    lua_pushstring(L, sess->message.c_str());
    lua_setfield(L, -2, "message");
    lua_newtable(L);
    int at = 1;
    for (const cad::Feature &feature : sess->document.tree.Features()) {
        lua_newtable(L);
        lua_pushinteger(L, feature.id);
        lua_setfield(L, -2, "id");
        lua_pushstring(L, feature.name.c_str());
        lua_setfield(L, -2, "name");
        lua_pushboolean(L, feature.suppressed ? 1 : 0);
        lua_setfield(L, -2, "suppressed");
        lua_pushnumber(L, feature.distance);
        lua_setfield(L, -2, "distance");
        lua_rawseti(L, -2, at++);
    }
    lua_setfield(L, -2, "tree");
    return 1;
}

int l_sketch_new(lua_State *L) {
    lua_pushinteger(L, GetEditor(L)->NewCadSketch());
    return 1;
}

// mep.sketch_add_point(buffer_id, x, y[, fixed]) -> point_id.
int l_sketch_add_point(lua_State *L) {
    const int buffer_id = static_cast<int>(luaL_checkinteger(L, 1));
    const int id = GetEditor(L)->CadSketchAddPoint(buffer_id, luaL_checknumber(L, 2), luaL_checknumber(L, 3),
                                                   lua_toboolean(L, 4) != 0);
    if (id < 0) return luaL_error(L, "not a sketch buffer: %d", buffer_id);
    lua_pushinteger(L, id);
    return 1;
}

// mep.sketch_add_line(buffer_id, x0, y0, x1, y1[, construction]) -> entity_id.
int l_sketch_add_line(lua_State *L) {
    const int buffer_id = static_cast<int>(luaL_checkinteger(L, 1));
    const int id = GetEditor(L)->CadSketchAddLine(buffer_id, luaL_checknumber(L, 2), luaL_checknumber(L, 3),
                                                  luaL_checknumber(L, 4), luaL_checknumber(L, 5),
                                                  lua_toboolean(L, 6) != 0);
    if (id < 0) return luaL_error(L, "not a sketch buffer: %d", buffer_id);
    lua_pushinteger(L, id);
    return 1;
}

// mep.sketch_add_line_from_points(buffer_id, start_point, end_point[, construction]) -> entity_id.
int l_sketch_add_line_from_points(lua_State *L) {
    const int buffer_id = static_cast<int>(luaL_checkinteger(L, 1));
    const int id = GetEditor(L)->CadSketchAddLineFromPoints(buffer_id, static_cast<int>(luaL_checkinteger(L, 2)),
                                                            static_cast<int>(luaL_checkinteger(L, 3)),
                                                            lua_toboolean(L, 4) != 0);
    if (id < 0) return luaL_error(L, "no such points, or not a sketch buffer: %d", buffer_id);
    lua_pushinteger(L, id);
    return 1;
}

// mep.sketch_add_arc(buffer_id, cx, cy, sx, sy, ex, ey[, ccw[, construction]]) -> entity_id.
int l_sketch_add_arc(lua_State *L) {
    const int buffer_id = static_cast<int>(luaL_checkinteger(L, 1));
    const bool ccw = lua_isnoneornil(L, 8) ? true : lua_toboolean(L, 8) != 0;
    const int id = GetEditor(L)->CadSketchAddArc(buffer_id, luaL_checknumber(L, 2), luaL_checknumber(L, 3),
                                                  luaL_checknumber(L, 4), luaL_checknumber(L, 5),
                                                  luaL_checknumber(L, 6), luaL_checknumber(L, 7), ccw,
                                                  lua_toboolean(L, 9) != 0);
    if (id < 0) return luaL_error(L, "not a sketch buffer: %d", buffer_id);
    lua_pushinteger(L, id);
    return 1;
}

// mep.sketch_add_circle(buffer_id, cx, cy, radius[, construction]) -> entity_id.
int l_sketch_add_circle(lua_State *L) {
    const int buffer_id = static_cast<int>(luaL_checkinteger(L, 1));
    const int id = GetEditor(L)->CadSketchAddCircle(buffer_id, luaL_checknumber(L, 2), luaL_checknumber(L, 3),
                                                     luaL_checknumber(L, 4), lua_toboolean(L, 5) != 0);
    if (id < 0) return luaL_error(L, "bad radius, or not a sketch buffer: %d", buffer_id);
    lua_pushinteger(L, id);
    return 1;
}

// mep.sketch_add_ellipse(buffer_id, cx, cy, major, minor, rotation[, construction]) -> entity_id.
int l_sketch_add_ellipse(lua_State *L) {
    const int buffer_id = static_cast<int>(luaL_checkinteger(L, 1));
    const int id = GetEditor(L)->CadSketchAddEllipse(buffer_id, luaL_checknumber(L, 2), luaL_checknumber(L, 3),
                                                      luaL_checknumber(L, 4), luaL_checknumber(L, 5),
                                                      luaL_checknumber(L, 6), lua_toboolean(L, 7) != 0);
    if (id < 0) return luaL_error(L, "bad axes, or not a sketch buffer: %d", buffer_id);
    lua_pushinteger(L, id);
    return 1;
}

// mep.sketch_add_rectangle(buffer_id, x0, y0, x1, y1[, construction]) -> {line_ids}.
int l_sketch_add_rectangle(lua_State *L) {
    const int buffer_id = static_cast<int>(luaL_checkinteger(L, 1));
    const std::vector<int> ids = GetEditor(L)->CadSketchAddRectangle(
        buffer_id, luaL_checknumber(L, 2), luaL_checknumber(L, 3), luaL_checknumber(L, 4),
        luaL_checknumber(L, 5), lua_toboolean(L, 6) != 0);
    if (ids.empty()) return luaL_error(L, "not a sketch buffer: %d", buffer_id);
    lua_newtable(L);
    for (std::size_t i = 0; i < ids.size(); ++i) {
        lua_pushinteger(L, ids[i]);
        lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
    }
    return 1;
}

// mep.sketch_constrain(buffer_id, kind[, points[, entities[, value]]]) -> constraint_id.
int l_sketch_constrain(lua_State *L) {
    const int buffer_id = static_cast<int>(luaL_checkinteger(L, 1));
    const std::string kind = luaL_checkstring(L, 2);
    const std::vector<int> points = ReadIdArray(L, 3);
    const std::vector<int> entities = ReadIdArray(L, 4);
    const double value = luaL_optnumber(L, 5, 0.0);
    const int id = GetEditor(L)->CadSketchConstrain(buffer_id, kind, points, entities, value);
    if (id < 0) {
        return luaL_error(L, "cannot apply '%s' to that geometry in buffer %d", kind.c_str(), buffer_id);
    }
    lua_pushinteger(L, id);
    return 1;
}

// mep.sketch_remove_constraint(buffer_id, constraint_id) -> bool.
int l_sketch_remove_constraint(lua_State *L) {
    lua_pushboolean(L, GetEditor(L)->CadSketchRemoveConstraint(static_cast<int>(luaL_checkinteger(L, 1)),
                                                                static_cast<int>(luaL_checkinteger(L, 2))));
    return 1;
}

// mep.sketch_delete_entity(buffer_id, entity_id) -> bool.
int l_sketch_delete_entity(lua_State *L) {
    lua_pushboolean(L, GetEditor(L)->CadSketchDeleteEntity(static_cast<int>(luaL_checkinteger(L, 1)),
                                                            static_cast<int>(luaL_checkinteger(L, 2))));
    return 1;
}

// mep.sketch_set_point(buffer_id, point_id, x, y) -> bool. Moves without solving.
int l_sketch_set_point(lua_State *L) {
    lua_pushboolean(L, GetEditor(L)->CadSketchSetPoint(static_cast<int>(luaL_checkinteger(L, 1)),
                                                        static_cast<int>(luaL_checkinteger(L, 2)),
                                                        luaL_checknumber(L, 3), luaL_checknumber(L, 4)));
    return 1;
}

// mep.sketch_set_point_fixed(buffer_id, point_id, fixed) -> bool.
int l_sketch_set_point_fixed(lua_State *L) {
    lua_pushboolean(L, GetEditor(L)->CadSketchSetPointFixed(static_cast<int>(luaL_checkinteger(L, 1)),
                                                             static_cast<int>(luaL_checkinteger(L, 2)),
                                                             lua_toboolean(L, 3) != 0));
    return 1;
}

// mep.sketch_set_construction(buffer_id, entity_id, construction) -> bool.
int l_sketch_set_construction(lua_State *L) {
    lua_pushboolean(L, GetEditor(L)->CadSketchSetConstruction(static_cast<int>(luaL_checkinteger(L, 1)),
                                                               static_cast<int>(luaL_checkinteger(L, 2)),
                                                               lua_toboolean(L, 3) != 0));
    return 1;
}

// mep.sketch_set_constraint_value(buffer_id, constraint_id, value) -> bool.
int l_sketch_set_constraint_value(lua_State *L) {
    lua_pushboolean(L, GetEditor(L)->CadSketchSetConstraintValue(static_cast<int>(luaL_checkinteger(L, 1)),
                                                                  static_cast<int>(luaL_checkinteger(L, 2)),
                                                                  luaL_checknumber(L, 3)));
    return 1;
}

// mep.sketch_drag_point(buffer_id, point_id, x, y) -> bool.
int l_sketch_drag_point(lua_State *L) {
    lua_pushboolean(L, GetEditor(L)->CadSketchDragPoint(static_cast<int>(luaL_checkinteger(L, 1)),
                                                         static_cast<int>(luaL_checkinteger(L, 2)),
                                                         luaL_checknumber(L, 3), luaL_checknumber(L, 4)));
    return 1;
}

// mep.sketch_select(buffer_id[, points[, entities]]) -> bool. Replaces
// the selection, which is what a constraint keystroke acts on.
int l_sketch_select(lua_State *L) {
    const int buffer_id = static_cast<int>(luaL_checkinteger(L, 1));
    lua_pushboolean(L, GetEditor(L)->CadSketchSelect(buffer_id, ReadIdArray(L, 2), ReadIdArray(L, 3)));
    return 1;
}

// mep.sketch_selection(buffer_id) -> {points=, entities=}.
int l_sketch_selection(lua_State *L) {
    const int buffer_id = static_cast<int>(luaL_checkinteger(L, 1));
    std::vector<int> points;
    std::vector<int> entities;
    GetEditor(L)->CadSketchGetSelection(buffer_id, &points, &entities);
    lua_newtable(L);
    auto push = [&](const std::vector<int> &ids, const char *name) {
        lua_newtable(L);
        for (std::size_t i = 0; i < ids.size(); ++i) {
            lua_pushinteger(L, ids[i]);
            lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
        }
        lua_setfield(L, -2, name);
    };
    push(points, "points");
    push(entities, "entities");
    return 1;
}

// mep.sketch_solve(buffer_id) -> table. The diagnosis: the same numbers
// the status line shows, so a script can check whether the sketch it just
// built is fully constrained instead of assuming so.
int l_sketch_solve(lua_State *L) {
    const int buffer_id = static_cast<int>(luaL_checkinteger(L, 1));
    GetEditor(L)->CadSketchSolve(buffer_id);
    const CadSketchSession *sess = RequireSketch(L, buffer_id);
    const cad::SketchDiagnosis &d = sess->diagnosis;
    lua_newtable(L);
    lua_pushstring(L, cad::SketchStatusName(static_cast<int>(d.status)));
    lua_setfield(L, -2, "status");
    lua_pushinteger(L, d.degrees_of_freedom);
    lua_setfield(L, -2, "degrees_of_freedom");
    lua_pushinteger(L, d.parameters);
    lua_setfield(L, -2, "parameters");
    lua_pushinteger(L, d.residuals);
    lua_setfield(L, -2, "residuals");
    lua_pushinteger(L, d.rank);
    lua_setfield(L, -2, "rank");
    lua_pushinteger(L, d.clusters);
    lua_setfield(L, -2, "clusters");
    lua_pushnumber(L, d.residual_norm);
    lua_setfield(L, -2, "residual_norm");
    auto push_ids = [&](const std::vector<cad::SketchId> &ids, const char *name) {
        lua_newtable(L);
        for (std::size_t i = 0; i < ids.size(); ++i) {
            lua_pushinteger(L, ids[i]);
            lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
        }
        lua_setfield(L, -2, name);
    };
    push_ids(d.redundant, "redundant");
    push_ids(d.conflicting, "conflicting");
    return 1;
}

// mep.sketch_list(buffer_id) -> {points=, entities=, constraints=}.
int l_sketch_list(lua_State *L) {
    const int buffer_id = static_cast<int>(luaL_checkinteger(L, 1));
    const CadSketchSession *sess = RequireSketch(L, buffer_id);
    lua_newtable(L);

    lua_newtable(L);
    int index = 1;
    for (const cad::SketchPoint &point : sess->sketch.Points()) {
        lua_newtable(L);
        lua_pushinteger(L, point.id);
        lua_setfield(L, -2, "id");
        lua_pushnumber(L, point.position.x);
        lua_setfield(L, -2, "x");
        lua_pushnumber(L, point.position.y);
        lua_setfield(L, -2, "y");
        lua_pushboolean(L, point.fixed);
        lua_setfield(L, -2, "fixed");
        lua_rawseti(L, -2, index++);
    }
    lua_setfield(L, -2, "points");

    lua_newtable(L);
    index = 1;
    for (const cad::SketchEntity &entity : sess->sketch.Entities()) {
        lua_newtable(L);
        lua_pushinteger(L, entity.id);
        lua_setfield(L, -2, "id");
        lua_pushstring(L, cad::SketchEntityKindName(entity.kind));
        lua_setfield(L, -2, "kind");
        lua_pushboolean(L, entity.construction);
        lua_setfield(L, -2, "construction");
        lua_newtable(L);
        for (std::size_t k = 0; k < entity.points.size(); ++k) {
            lua_pushinteger(L, entity.points[k]);
            lua_rawseti(L, -2, static_cast<lua_Integer>(k + 1));
        }
        lua_setfield(L, -2, "points");
        double radius = 0.0;
        if (sess->sketch.Radius(entity.id, &radius)) {
            lua_pushnumber(L, radius);
            lua_setfield(L, -2, "radius");
        }
        lua_rawseti(L, -2, index++);
    }
    lua_setfield(L, -2, "entities");

    lua_newtable(L);
    index = 1;
    for (const cad::SketchConstraint &constraint : sess->sketch.Constraints()) {
        lua_newtable(L);
        lua_pushinteger(L, constraint.id);
        lua_setfield(L, -2, "id");
        lua_pushstring(L, cad::ConstraintKindName(constraint.kind));
        lua_setfield(L, -2, "kind");
        lua_pushnumber(L, constraint.value);
        lua_setfield(L, -2, "value");
        lua_pushboolean(L, constraint.driving);
        lua_setfield(L, -2, "driving");
        lua_rawseti(L, -2, index++);
    }
    lua_setfield(L, -2, "constraints");
    return 1;
}

// mep.sketch_profiles(buffer_id) -> array of {area=, holes=, interior={x,y}}.
int l_sketch_profiles(lua_State *L) {
    const int buffer_id = static_cast<int>(luaL_checkinteger(L, 1));
    const CadSketchSession *sess = RequireSketch(L, buffer_id);
    lua_newtable(L);
    for (std::size_t i = 0; i < sess->profiles.size(); ++i) {
        const cad::Sketch::Profile &profile = sess->profiles[i];
        lua_newtable(L);
        lua_pushnumber(L, profile.area);
        lua_setfield(L, -2, "area");
        lua_pushinteger(L, static_cast<lua_Integer>(profile.holes.size()));
        lua_setfield(L, -2, "holes");
        lua_pushnumber(L, profile.interior.x);
        lua_setfield(L, -2, "interior_x");
        lua_pushnumber(L, profile.interior.y);
        lua_setfield(L, -2, "interior_y");
        lua_newtable(L);
        for (std::size_t k = 0; k < profile.outer.size(); ++k) {
            lua_pushinteger(L, profile.outer[k].entity);
            lua_rawseti(L, -2, static_cast<lua_Integer>(k + 1));
        }
        lua_setfield(L, -2, "outer_entities");
        lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
    }
    return 1;
}

// mep.model_add_primitive(buffer_id, kind[, transform]) -> object_id.
// `transform`, if given, is a {position=, rotation=, scale=} table applied
// right after creation (each sub-field optional, {x=,y=,z=} tables).
int l_model_add_primitive(lua_State *L) {
    int buffer_id = static_cast<int>(luaL_checkinteger(L, 1));
    std::string kind_name = luaL_checkstring(L, 2);
    PrimitiveKind kind = ParsePrimitiveKindName(kind_name);
    if (kind == PrimitiveKind::None) return luaL_error(L, "unknown primitive kind: %s", kind_name.c_str());
    int id = GetEditor(L)->Model3DAddPrimitive(buffer_id, kind);
    if (id < 0) return luaL_error(L, "not a 3D-modeler buffer: %d", buffer_id);
    if (lua_istable(L, 3)) {
        Vec3f position, rotation, scale{1, 1, 1};
        bool has_position = ReadVec3Field(L, 3, "position", &position);
        bool has_rotation = ReadVec3Field(L, 3, "rotation", &rotation);
        bool has_scale = ReadVec3Field(L, 3, "scale", &scale);
        if (has_position || has_rotation || has_scale) {
            GetEditor(L)->Model3DSetTransform(buffer_id, id, has_position, position, has_rotation, rotation, has_scale, scale);
        }
    }
    lua_pushinteger(L, id);
    return 1;
}

// mep.model_delete_object(buffer_id, object_id) -> bool.
// mep.model_delete_object(buffer_id, object_id, cascade?) -> bool. cascade (default false) also
// deletes every transitive descendant instead of just un-parenting them.
int l_model_delete_object(lua_State *L) {
    int buffer_id = static_cast<int>(luaL_checkinteger(L, 1));
    int object_id = static_cast<int>(luaL_checkinteger(L, 2));
    bool cascade = lua_toboolean(L, 3) != 0;
    lua_pushboolean(L, GetEditor(L)->Model3DDeleteObject(buffer_id, object_id, cascade));
    return 1;
}

// mep.model_duplicate_object(buffer_id, object_id, cascade?) -> new_object_id (-1 on failure). cascade
// (default false) also duplicates every transitive descendant, re-parented to mirror the original
// hierarchy under the new copy.
int l_model_duplicate_object(lua_State *L) {
    int buffer_id = static_cast<int>(luaL_checkinteger(L, 1));
    int object_id = static_cast<int>(luaL_checkinteger(L, 2));
    bool cascade = lua_toboolean(L, 3) != 0;
    lua_pushinteger(L, GetEditor(L)->Model3DDuplicateObject(buffer_id, object_id, cascade));
    return 1;
}

// mep.model_set_transform(buffer_id, object_id, {position=, rotation=, scale=}) -> bool.
// Each of position/rotation/scale is optional -- only the ones given are
// applied (see Editor::Model3DSetTransform's own has_* flags).
int l_model_set_transform(lua_State *L) {
    int buffer_id = static_cast<int>(luaL_checkinteger(L, 1));
    int object_id = static_cast<int>(luaL_checkinteger(L, 2));
    luaL_checktype(L, 3, LUA_TTABLE);
    Vec3f position, rotation, scale;
    bool has_position = ReadVec3Field(L, 3, "position", &position);
    bool has_rotation = ReadVec3Field(L, 3, "rotation", &rotation);
    bool has_scale = ReadVec3Field(L, 3, "scale", &scale);
    lua_pushboolean(
        L, GetEditor(L)->Model3DSetTransform(buffer_id, object_id, has_position, position, has_rotation, rotation, has_scale, scale));
    return 1;
}

// mep.model_set_material(buffer_id, object_id, {r=, g=, b=, a=}) -> bool. r/g/b/a are 0..1 floats;
// a defaults to 1.0 if omitted.
int l_model_set_material(lua_State *L) {
    int buffer_id = static_cast<int>(luaL_checkinteger(L, 1));
    int object_id = static_cast<int>(luaL_checkinteger(L, 2));
    luaL_checktype(L, 3, LUA_TTABLE);
    RgbaColorF color;
    lua_getfield(L, 3, "r");
    color.r = static_cast<float>(luaL_optnumber(L, -1, 0));
    lua_pop(L, 1);
    lua_getfield(L, 3, "g");
    color.g = static_cast<float>(luaL_optnumber(L, -1, 0));
    lua_pop(L, 1);
    lua_getfield(L, 3, "b");
    color.b = static_cast<float>(luaL_optnumber(L, -1, 0));
    lua_pop(L, 1);
    lua_getfield(L, 3, "a");
    color.a = static_cast<float>(luaL_optnumber(L, -1, 1.0));
    lua_pop(L, 1);
    lua_pushboolean(L, GetEditor(L)->Model3DSetMaterial(buffer_id, object_id, color));
    return 1;
}

// mep.model_set_texture(buffer_id, object_id, path) -> bool. `path` is an image file
// (PNG/JPG/BMP/...); pass "" to clear the texture (falls back to flat color). The texture is
// sampled and then tinted by the object's own color, same as glTF's baseColorTexture +
// baseColorFactor.
int l_model_set_texture(lua_State *L) {
    int buffer_id = static_cast<int>(luaL_checkinteger(L, 1));
    int object_id = static_cast<int>(luaL_checkinteger(L, 2));
    const char *path = luaL_checkstring(L, 3);
    lua_pushboolean(L, GetEditor(L)->Model3DSetTexture(buffer_id, object_id, path));
    return 1;
}

// mep.model_rename_object(buffer_id, object_id, name) -> bool.
int l_model_rename_object(lua_State *L) {
    int buffer_id = static_cast<int>(luaL_checkinteger(L, 1));
    int object_id = static_cast<int>(luaL_checkinteger(L, 2));
    const char *name = luaL_checkstring(L, 3);
    lua_pushboolean(L, GetEditor(L)->Model3DRenameObject(buffer_id, object_id, name));
    return 1;
}

// mep.model_set_visible(buffer_id, object_id, visible) -> bool.
int l_model_set_visible(lua_State *L) {
    int buffer_id = static_cast<int>(luaL_checkinteger(L, 1));
    int object_id = static_cast<int>(luaL_checkinteger(L, 2));
    bool visible = lua_toboolean(L, 3);
    lua_pushboolean(L, GetEditor(L)->Model3DSetVisible(buffer_id, object_id, visible));
    return 1;
}

// mep.model_select(buffer_id, {object_id, ...}) -- replaces the current selection, silently
// dropping any id that doesn't exist.
int l_model_select(lua_State *L) {
    int buffer_id = static_cast<int>(luaL_checkinteger(L, 1));
    luaL_checktype(L, 2, LUA_TTABLE);
    std::vector<int> ids;
    lua_Integer n = static_cast<lua_Integer>(lua_rawlen(L, 2));
    for (lua_Integer i = 1; i <= n; i++) {
        lua_rawgeti(L, 2, i);
        ids.push_back(static_cast<int>(luaL_optinteger(L, -1, -1)));
        lua_pop(L, 1);
    }
    GetEditor(L)->Model3DSetSelection(buffer_id, ids);
    return 0;
}

// mep.model_get_selection(buffer_id) -> array of currently selected object ids.
int l_model_get_selection(lua_State *L) {
    int buffer_id = static_cast<int>(luaL_checkinteger(L, 1));
    const Model3DSession *sess = GetEditor(L)->GetModel3D(buffer_id);
    if (!sess) return luaL_error(L, "not a 3D-modeler buffer: %d", buffer_id);
    lua_newtable(L);
    for (size_t i = 0; i < sess->selection.size(); i++) {
        lua_pushinteger(L, sess->selection[i]);
        lua_rawseti(L, -2, static_cast<int>(i) + 1);
    }
    return 1;
}

// mep.model_camera_set(buffer_id, {target=, yaw=, pitch=, distance=, fov=}) -- each field
// optional, only given ones are applied.
int l_model_camera_set(lua_State *L) {
    int buffer_id = static_cast<int>(luaL_checkinteger(L, 1));
    luaL_checktype(L, 2, LUA_TTABLE);
    Model3DCameraParams params;
    params.has_target = ReadVec3Field(L, 2, "target", &params.target);
    lua_getfield(L, 2, "yaw");
    params.has_yaw = !lua_isnil(L, -1);
    params.yaw = static_cast<float>(luaL_optnumber(L, -1, 0));
    lua_pop(L, 1);
    lua_getfield(L, 2, "pitch");
    params.has_pitch = !lua_isnil(L, -1);
    params.pitch = static_cast<float>(luaL_optnumber(L, -1, 0));
    lua_pop(L, 1);
    lua_getfield(L, 2, "distance");
    params.has_distance = !lua_isnil(L, -1);
    params.distance = static_cast<float>(luaL_optnumber(L, -1, 0));
    lua_pop(L, 1);
    lua_getfield(L, 2, "fov");
    params.has_fov = !lua_isnil(L, -1);
    params.fov = static_cast<float>(luaL_optnumber(L, -1, 0));
    lua_pop(L, 1);
    GetEditor(L)->Model3DSetCamera(buffer_id, params);
    return 0;
}

// mep.model_camera_get(buffer_id) -> {target=, yaw=, pitch=, distance=, fov=}.
int l_model_camera_get(lua_State *L) {
    int buffer_id = static_cast<int>(luaL_checkinteger(L, 1));
    const Model3DSession *sess = GetEditor(L)->GetModel3D(buffer_id);
    if (!sess) return luaL_error(L, "not a 3D-modeler buffer: %d", buffer_id);
    lua_newtable(L);
    PushVec3(L, sess->camera_target);
    lua_setfield(L, -2, "target");
    lua_pushnumber(L, static_cast<lua_Number>(sess->camera_yaw));
    lua_setfield(L, -2, "yaw");
    lua_pushnumber(L, static_cast<lua_Number>(sess->camera_pitch));
    lua_setfield(L, -2, "pitch");
    lua_pushnumber(L, static_cast<lua_Number>(sess->camera_distance));
    lua_setfield(L, -2, "distance");
    lua_pushnumber(L, static_cast<lua_Number>(sess->camera_fov));
    lua_setfield(L, -2, "fov");
    return 1;
}

// mep.model_undo(buffer_id) / mep.model_redo(buffer_id).
int l_model_undo(lua_State *L) {
    GetEditor(L)->UndoModel3D(static_cast<int>(luaL_checkinteger(L, 1)));
    return 0;
}
int l_model_redo(lua_State *L) {
    GetEditor(L)->RedoModel3D(static_cast<int>(luaL_checkinteger(L, 1)));
    return 0;
}

// mep.model_set_view(buffer_id, {show_grid=, wireframe=, snap=, show_textures=, unlit=}) -- each
// field optional, not undoable.
int l_model_set_view(lua_State *L) {
    int buffer_id = static_cast<int>(luaL_checkinteger(L, 1));
    luaL_checktype(L, 2, LUA_TTABLE);
    lua_getfield(L, 2, "show_grid");
    bool has_show_grid = !lua_isnil(L, -1);
    bool show_grid = lua_toboolean(L, -1) != 0;
    lua_pop(L, 1);
    lua_getfield(L, 2, "wireframe");
    bool has_wireframe = !lua_isnil(L, -1);
    bool wireframe = lua_toboolean(L, -1) != 0;
    lua_pop(L, 1);
    lua_getfield(L, 2, "snap");
    bool has_snap = !lua_isnil(L, -1);
    bool snap = lua_toboolean(L, -1) != 0;
    lua_pop(L, 1);
    lua_getfield(L, 2, "show_textures");
    bool has_show_textures = !lua_isnil(L, -1);
    bool show_textures = lua_toboolean(L, -1) != 0;
    lua_pop(L, 1);
    lua_getfield(L, 2, "unlit");
    bool has_unlit = !lua_isnil(L, -1);
    bool unlit = lua_toboolean(L, -1) != 0;
    lua_pop(L, 1);
    GetEditor(L)->Model3DSetView(buffer_id, has_show_grid, show_grid, has_wireframe, wireframe, has_snap, snap,
                                  has_show_textures, show_textures, has_unlit, unlit);
    return 0;
}

// mep.model_frame_all(buffer_id) -- reframes the orbit camera to fit the whole scene.
int l_model_frame_all(lua_State *L) {
    GetEditor(L)->Model3DFrameAll(static_cast<int>(luaL_checkinteger(L, 1)));
    return 0;
}

// mep.model_set_transforms(buffer_id, {{object_id=, position=, rotation=, scale=}, ...}) -> count
// actually applied. One round-trip for many objects, added after live dogfooding found repositioning
// an 11-object scene one call per object too slow.
int l_model_set_transforms(lua_State *L) {
    int buffer_id = static_cast<int>(luaL_checkinteger(L, 1));
    luaL_checktype(L, 2, LUA_TTABLE);
    std::vector<Model3DTransformUpdate> updates;
    lua_Integer n = static_cast<lua_Integer>(lua_rawlen(L, 2));
    for (lua_Integer i = 1; i <= n; i++) {
        lua_rawgeti(L, 2, i);
        int idx = lua_gettop(L);
        Model3DTransformUpdate u;
        lua_getfield(L, idx, "object_id");
        u.object_id = static_cast<int>(luaL_optinteger(L, -1, -1));
        lua_pop(L, 1);
        u.has_position = ReadVec3Field(L, idx, "position", &u.position);
        u.has_rotation = ReadVec3Field(L, idx, "rotation", &u.rotation_deg);
        u.has_scale = ReadVec3Field(L, idx, "scale", &u.scale);
        updates.push_back(u);
        lua_pop(L, 1);
    }
    lua_pushinteger(L, GetEditor(L)->Model3DSetTransformsBatch(buffer_id, updates));
    return 1;
}

// mep.model_set_materials(buffer_id, {{object_id=, r=, g=, b=, a=}, ...}) -> count actually applied.
// Same batching motivation as mep.model_set_transforms above.
int l_model_set_materials(lua_State *L) {
    int buffer_id = static_cast<int>(luaL_checkinteger(L, 1));
    luaL_checktype(L, 2, LUA_TTABLE);
    std::vector<Model3DMaterialUpdate> updates;
    lua_Integer n = static_cast<lua_Integer>(lua_rawlen(L, 2));
    for (lua_Integer i = 1; i <= n; i++) {
        lua_rawgeti(L, 2, i);
        int idx = lua_gettop(L);
        Model3DMaterialUpdate u;
        lua_getfield(L, idx, "object_id");
        u.object_id = static_cast<int>(luaL_optinteger(L, -1, -1));
        lua_pop(L, 1);
        lua_getfield(L, idx, "r");
        u.color.r = static_cast<float>(luaL_optnumber(L, -1, 0));
        lua_pop(L, 1);
        lua_getfield(L, idx, "g");
        u.color.g = static_cast<float>(luaL_optnumber(L, -1, 0));
        lua_pop(L, 1);
        lua_getfield(L, idx, "b");
        u.color.b = static_cast<float>(luaL_optnumber(L, -1, 0));
        lua_pop(L, 1);
        lua_getfield(L, idx, "a");
        u.color.a = static_cast<float>(luaL_optnumber(L, -1, 1.0));
        lua_pop(L, 1);
        updates.push_back(u);
        lua_pop(L, 1);
    }
    lua_pushinteger(L, GetEditor(L)->Model3DSetMaterialsBatch(buffer_id, updates));
    return 1;
}

// mep.model_delete_objects(buffer_id, {object_id, ...}, cascade?) -> count actually deleted.
int l_model_delete_objects(lua_State *L) {
    int buffer_id = static_cast<int>(luaL_checkinteger(L, 1));
    luaL_checktype(L, 2, LUA_TTABLE);
    std::vector<int> ids;
    lua_Integer n = static_cast<lua_Integer>(lua_rawlen(L, 2));
    for (lua_Integer i = 1; i <= n; i++) {
        lua_rawgeti(L, 2, i);
        ids.push_back(static_cast<int>(luaL_optinteger(L, -1, -1)));
        lua_pop(L, 1);
    }
    bool cascade = lua_toboolean(L, 3) != 0;
    lua_pushinteger(L, GetEditor(L)->Model3DDeleteObjectsBatch(buffer_id, ids, cascade));
    return 1;
}

// mep.model_duplicate_mirrored(buffer_id, object_id, axis) -> new_object_id (-1 on failure). axis is
// "x"/"y"/"z" -- mirrors position across that axis through the origin, and reflects the copy's own
// rotation to match (exact for a simple single-axis rotation, see the .cpp for the general caveat).
int l_model_duplicate_mirrored(lua_State *L) {
    int buffer_id = static_cast<int>(luaL_checkinteger(L, 1));
    int object_id = static_cast<int>(luaL_checkinteger(L, 2));
    const char *axis = luaL_checkstring(L, 3);
    lua_pushinteger(L, GetEditor(L)->Model3DDuplicateMirrored(buffer_id, object_id, axis[0]));
    return 1;
}

// mep.model_radial_array(buffer_id, object_id, count, axis) -> array of the `count - 1` new object
// ids (the original is left as-is and not included). Evenly arrays copies around `axis` through the
// origin -- e.g. a fin offset from the origin on X, arrayed 4x around Y, lands one at each 90-degree
// step, each still facing outward the way the original did.
int l_model_radial_array(lua_State *L) {
    int buffer_id = static_cast<int>(luaL_checkinteger(L, 1));
    int object_id = static_cast<int>(luaL_checkinteger(L, 2));
    int count = static_cast<int>(luaL_checkinteger(L, 3));
    const char *axis = luaL_checkstring(L, 4);
    std::vector<int> ids = GetEditor(L)->Model3DRadialArray(buffer_id, object_id, count, axis[0]);
    lua_newtable(L);
    for (size_t i = 0; i < ids.size(); i++) {
        lua_pushinteger(L, ids[i]);
        lua_rawseti(L, -2, static_cast<int>(i) + 1);
    }
    return 1;
}

// mep.model_group_objects(buffer_id, object_ids) -> new group_id (-1 on failure). Creates an empty
// group node (no mesh, invisible in the viewport) at the centroid of object_ids and parents each of
// them under it -- Object3D::parent is an organizational/group-move link only, never composed into a
// child's own transform, so this doesn't move or change how anything renders.
int l_model_group_objects(lua_State *L) {
    int buffer_id = static_cast<int>(luaL_checkinteger(L, 1));
    luaL_checktype(L, 2, LUA_TTABLE);
    std::vector<int> ids;
    lua_Integer n = static_cast<lua_Integer>(lua_rawlen(L, 2));
    for (lua_Integer i = 1; i <= n; i++) {
        lua_rawgeti(L, 2, i);
        ids.push_back(static_cast<int>(luaL_optinteger(L, -1, -1)));
        lua_pop(L, 1);
    }
    lua_pushinteger(L, GetEditor(L)->Model3DGroupObjects(buffer_id, ids));
    return 1;
}

// mep.model_set_parent(buffer_id, object_id, parent_id) -> bool. parent_id may be -1/nil to clear
// (un-parent). Fails (returns false) on a nonexistent object/parent, parent_id == object_id, or a
// parent_id that's already a descendant of object_id (would create a cycle).
int l_model_set_parent(lua_State *L) {
    int buffer_id = static_cast<int>(luaL_checkinteger(L, 1));
    int object_id = static_cast<int>(luaL_checkinteger(L, 2));
    int parent_id = lua_isnoneornil(L, 3) ? -1 : static_cast<int>(luaL_checkinteger(L, 3));
    lua_pushboolean(L, GetEditor(L)->Model3DSetParent(buffer_id, object_id, parent_id));
    return 1;
}

// mep.model_list_vertices(buffer_id, object_id) -> array of {index=, x=, y=, z=} (local mesh space,
// pre-object-transform). Empty for an object with no mesh (an empty group node).
int l_model_list_vertices(lua_State *L) {
    int buffer_id = static_cast<int>(luaL_checkinteger(L, 1));
    int object_id = static_cast<int>(luaL_checkinteger(L, 2));
    const Model3DSession *sess = GetEditor(L)->GetModel3D(buffer_id);
    if (!sess) return luaL_error(L, "not a 3D-modeler buffer: %d", buffer_id);
    const Object3D *obj = sess->scene.FindObject(object_id);
    if (!obj) return luaL_error(L, "no such object: %d", object_id);
    lua_newtable(L);
    if (obj->mesh_index >= 0 && obj->mesh_index < static_cast<int>(sess->scene.meshes.size())) {
        const MeshData &md = sess->scene.meshes[static_cast<size_t>(obj->mesh_index)];
        bool has_normals = !md.normals.empty();
        for (int v = 0; v < md.VertexCount(); v++) {
            lua_newtable(L);
            lua_pushinteger(L, v);
            lua_setfield(L, -2, "index");
            lua_pushnumber(L, static_cast<lua_Number>(md.positions[static_cast<size_t>(v) * 3 + 0]));
            lua_setfield(L, -2, "x");
            lua_pushnumber(L, static_cast<lua_Number>(md.positions[static_cast<size_t>(v) * 3 + 1]));
            lua_setfield(L, -2, "y");
            lua_pushnumber(L, static_cast<lua_Number>(md.positions[static_cast<size_t>(v) * 3 + 2]));
            lua_setfield(L, -2, "z");
            if (has_normals) {
                lua_pushnumber(L, static_cast<lua_Number>(md.normals[static_cast<size_t>(v) * 3 + 0]));
                lua_setfield(L, -2, "nx");
                lua_pushnumber(L, static_cast<lua_Number>(md.normals[static_cast<size_t>(v) * 3 + 1]));
                lua_setfield(L, -2, "ny");
                lua_pushnumber(L, static_cast<lua_Number>(md.normals[static_cast<size_t>(v) * 3 + 2]));
                lua_setfield(L, -2, "nz");
            }
            lua_rawseti(L, -2, v + 1);
        }
    }
    return 1;
}

// mep.model_list_triangles(buffer_id, object_id) -> array of {index, a, b, c} (vertex-unit indices of
// each triangle's 3 corners). Read-only mesh-connectivity introspection -- without this, an agent has
// no way to discover which vertices actually form a triangle together (the thing subdivide/extrude/
// inset/make_face all key off of) besides the positions alone.
int l_model_list_triangles(lua_State *L) {
    int buffer_id = static_cast<int>(luaL_checkinteger(L, 1));
    int object_id = static_cast<int>(luaL_checkinteger(L, 2));
    const Model3DSession *sess = GetEditor(L)->GetModel3D(buffer_id);
    if (!sess) return luaL_error(L, "not a 3D-modeler buffer: %d", buffer_id);
    const Object3D *obj = sess->scene.FindObject(object_id);
    if (!obj) return luaL_error(L, "no such object: %d", object_id);
    lua_newtable(L);
    if (obj->mesh_index >= 0 && obj->mesh_index < static_cast<int>(sess->scene.meshes.size())) {
        const MeshData &md = sess->scene.meshes[static_cast<size_t>(obj->mesh_index)];
        for (int t = 0; t < md.TriangleCount(); t++) {
            lua_newtable(L);
            lua_pushinteger(L, t);
            lua_setfield(L, -2, "index");
            lua_pushinteger(L, md.indices[static_cast<size_t>(t) * 3 + 0]);
            lua_setfield(L, -2, "a");
            lua_pushinteger(L, md.indices[static_cast<size_t>(t) * 3 + 1]);
            lua_setfield(L, -2, "b");
            lua_pushinteger(L, md.indices[static_cast<size_t>(t) * 3 + 2]);
            lua_setfield(L, -2, "c");
            lua_rawseti(L, -2, t + 1);
        }
    }
    return 1;
}

// mep.model_set_vertex_position(buffer_id, object_id, vertex_index, {x=, y=, z=}) -> bool. Position
// is local mesh space (pre-object-transform). Transparently gives the object its own private mesh
// copy first if it currently shares one with another object (see Scene::EnsureUniqueMesh).
int l_model_set_vertex_position(lua_State *L) {
    int buffer_id = static_cast<int>(luaL_checkinteger(L, 1));
    int object_id = static_cast<int>(luaL_checkinteger(L, 2));
    int vertex_index = static_cast<int>(luaL_checkinteger(L, 3));
    luaL_checktype(L, 4, LUA_TTABLE);
    Vec3f pos;
    lua_getfield(L, 4, "x");
    pos.x = static_cast<float>(luaL_optnumber(L, -1, 0));
    lua_pop(L, 1);
    lua_getfield(L, 4, "y");
    pos.y = static_cast<float>(luaL_optnumber(L, -1, 0));
    lua_pop(L, 1);
    lua_getfield(L, 4, "z");
    pos.z = static_cast<float>(luaL_optnumber(L, -1, 0));
    lua_pop(L, 1);
    lua_pushboolean(L, GetEditor(L)->Model3DSetVertexPosition(buffer_id, object_id, vertex_index, pos));
    return 1;
}

// mep.model_delete_vertices(buffer_id, object_id, vertex_indices) -> bool. Deletes the given
// vertices (vertex-units indices) and every triangle referencing any of them, leaving a hole rather
// than retriangulating. Safely clones a shared mesh first, same as mep.model_set_vertex_position.
int l_model_delete_vertices(lua_State *L) {
    int buffer_id = static_cast<int>(luaL_checkinteger(L, 1));
    int object_id = static_cast<int>(luaL_checkinteger(L, 2));
    luaL_checktype(L, 3, LUA_TTABLE);
    std::vector<int> vertex_indices;
    lua_Integer n = static_cast<lua_Integer>(lua_rawlen(L, 3));
    for (lua_Integer i = 1; i <= n; i++) {
        lua_rawgeti(L, 3, i);
        vertex_indices.push_back(static_cast<int>(luaL_optinteger(L, -1, -1)));
        lua_pop(L, 1);
    }
    lua_pushboolean(L, GetEditor(L)->Model3DDeleteVertices(buffer_id, object_id, vertex_indices));
    return 1;
}

// mep.model_merge_vertices(buffer_id, object_id, vertex_indices) -> bool. Welds the given vertices
// (vertex-units indices) into a single vertex at their averaged position/normal/texcoord, dropping any
// triangle that becomes degenerate as a result. Safely clones a shared mesh first, same as
// mep.model_set_vertex_position. Fewer than 2 distinct valid indices is a harmless no-op.
int l_model_merge_vertices(lua_State *L) {
    int buffer_id = static_cast<int>(luaL_checkinteger(L, 1));
    int object_id = static_cast<int>(luaL_checkinteger(L, 2));
    luaL_checktype(L, 3, LUA_TTABLE);
    std::vector<int> vertex_indices;
    lua_Integer n = static_cast<lua_Integer>(lua_rawlen(L, 3));
    for (lua_Integer i = 1; i <= n; i++) {
        lua_rawgeti(L, 3, i);
        vertex_indices.push_back(static_cast<int>(luaL_optinteger(L, -1, -1)));
        lua_pop(L, 1);
    }
    lua_pushboolean(L, GetEditor(L)->Model3DMergeVertices(buffer_id, object_id, vertex_indices));
    return 1;
}

// mep.model_recalculate_normals(buffer_id, object_id) -> bool. Recomputes an object's mesh's per-vertex
// normals from its current triangle geometry (smooth/averaged, see MeshData::RecalculateNormals). Has
// zero visible effect on this app's own rendering (its shaders never read normals) -- fixes up normals
// left stale by vertex edits for tools that do read them on export, e.g. Blender.
int l_model_recalculate_normals(lua_State *L) {
    int buffer_id = static_cast<int>(luaL_checkinteger(L, 1));
    int object_id = static_cast<int>(luaL_checkinteger(L, 2));
    lua_pushboolean(L, GetEditor(L)->Model3DRecalculateNormals(buffer_id, object_id));
    return 1;
}

namespace {
std::vector<int> ReadIntArray(lua_State *L, int index) {
    luaL_checktype(L, index, LUA_TTABLE);
    std::vector<int> out;
    lua_Integer n = static_cast<lua_Integer>(lua_rawlen(L, index));
    for (lua_Integer i = 1; i <= n; i++) {
        lua_rawgeti(L, index, i);
        out.push_back(static_cast<int>(luaL_optinteger(L, -1, -1)));
        lua_pop(L, 1);
    }
    return out;
}

void PushIntArray(lua_State *L, const std::vector<int> &values) {
    lua_newtable(L);
    for (size_t i = 0; i < values.size(); i++) {
        lua_pushinteger(L, values[i]);
        lua_rawseti(L, -2, static_cast<int>(i + 1));
    }
}
}  // namespace

// mep.model_subdivide_faces(buffer_id, object_id, vertex_indices) -> table of new centroid vertex
// indices (empty if nothing was subdivided). Centroid-subdivides every triangle whose all 3 corners are
// in vertex_indices -- this app's stand-in for real face-selection tooling, same as merge/extrude.
int l_model_subdivide_faces(lua_State *L) {
    int buffer_id = static_cast<int>(luaL_checkinteger(L, 1));
    int object_id = static_cast<int>(luaL_checkinteger(L, 2));
    std::vector<int> vertex_indices = ReadIntArray(L, 3);
    PushIntArray(L, GetEditor(L)->Model3DSubdivideFaces(buffer_id, object_id, vertex_indices));
    return 1;
}

// mep.model_extrude_faces(buffer_id, object_id, vertex_indices, distance) -> table of new "cap" vertex
// indices (empty on no-op/failure). Extrudes the face formed by every triangle whose all 3 corners are
// in vertex_indices, along that face's own geometrically-derived normal.
int l_model_extrude_faces(lua_State *L) {
    int buffer_id = static_cast<int>(luaL_checkinteger(L, 1));
    int object_id = static_cast<int>(luaL_checkinteger(L, 2));
    std::vector<int> vertex_indices = ReadIntArray(L, 3);
    float distance = static_cast<float>(luaL_checknumber(L, 4));
    PushIntArray(L, GetEditor(L)->Model3DExtrudeFaces(buffer_id, object_id, vertex_indices, distance));
    return 1;
}

// mep.model_dissolve_vertex(buffer_id, object_id, vertex_index) -> bool. Removes one vertex and patches
// the surrounding faces back together where possible (falls back to a plain hole-leaving removal
// otherwise -- see Editor::Model3DDissolveVertex).
int l_model_dissolve_vertex(lua_State *L) {
    int buffer_id = static_cast<int>(luaL_checkinteger(L, 1));
    int object_id = static_cast<int>(luaL_checkinteger(L, 2));
    int vertex_index = static_cast<int>(luaL_checkinteger(L, 3));
    lua_pushboolean(L, GetEditor(L)->Model3DDissolveVertex(buffer_id, object_id, vertex_index));
    return 1;
}

// mep.model_inset_faces(buffer_id, object_id, vertex_indices, amount) -> table of new cap vertex
// indices (empty on no-op/failure). Insets the face formed by every triangle whose all 3 corners are in
// vertex_indices, moving each duplicate toward the face group's own centroid by amount (0..1, clamped).
int l_model_inset_faces(lua_State *L) {
    int buffer_id = static_cast<int>(luaL_checkinteger(L, 1));
    int object_id = static_cast<int>(luaL_checkinteger(L, 2));
    std::vector<int> vertex_indices = ReadIntArray(L, 3);
    float amount = static_cast<float>(luaL_checknumber(L, 4));
    PushIntArray(L, GetEditor(L)->Model3DInsetFaces(buffer_id, object_id, vertex_indices, amount));
    return 1;
}

// mep.model_add_vertex(buffer_id, object_id, {x,y,z}) -> vertex_index (-1 on failure). Appends one new,
// isolated vertex -- no triangle references it until connected via mep.model_make_face or similar.
int l_model_add_vertex(lua_State *L) {
    int buffer_id = static_cast<int>(luaL_checkinteger(L, 1));
    int object_id = static_cast<int>(luaL_checkinteger(L, 2));
    luaL_checktype(L, 3, LUA_TTABLE);
    Vec3f pos;
    lua_getfield(L, 3, "x");
    pos.x = static_cast<float>(luaL_optnumber(L, -1, 0));
    lua_pop(L, 1);
    lua_getfield(L, 3, "y");
    pos.y = static_cast<float>(luaL_optnumber(L, -1, 0));
    lua_pop(L, 1);
    lua_getfield(L, 3, "z");
    pos.z = static_cast<float>(luaL_optnumber(L, -1, 0));
    lua_pop(L, 1);
    lua_pushinteger(L, GetEditor(L)->Model3DAddVertex(buffer_id, object_id, pos));
    return 1;
}

// mep.model_make_face(buffer_id, object_id, vertex_indices) -> bool. Connects existing vertices into
// new triangle(s), fan-triangulated from the first one -- Blender's own "Make Edge/Face" in spirit.
int l_model_make_face(lua_State *L) {
    int buffer_id = static_cast<int>(luaL_checkinteger(L, 1));
    int object_id = static_cast<int>(luaL_checkinteger(L, 2));
    std::vector<int> vertex_indices = ReadIntArray(L, 3);
    lua_pushboolean(L, GetEditor(L)->Model3DMakeFace(buffer_id, object_id, vertex_indices));
    return 1;
}

// mep.model_merge_by_distance(buffer_id, object_id, threshold) -> removed_count. Automatically welds
// every group of vertices whose positions are all mutually within threshold of each other -- Blender's
// own "Merge by Distance"/"Remove Doubles". threshold=0 welds only exact position duplicates.
int l_model_merge_by_distance(lua_State *L) {
    int buffer_id = static_cast<int>(luaL_checkinteger(L, 1));
    int object_id = static_cast<int>(luaL_checkinteger(L, 2));
    float threshold = static_cast<float>(luaL_checknumber(L, 3));
    lua_pushinteger(L, GetEditor(L)->Model3DMergeByDistance(buffer_id, object_id, threshold));
    return 1;
}

// mep.model_flip_normals(buffer_id, object_id) -> bool. Reverses every triangle's winding and negates
// every vertex normal -- the fix for geometry that renders inside-out.
int l_model_flip_normals(lua_State *L) {
    int buffer_id = static_cast<int>(luaL_checkinteger(L, 1));
    int object_id = static_cast<int>(luaL_checkinteger(L, 2));
    lua_pushboolean(L, GetEditor(L)->Model3DFlipNormals(buffer_id, object_id));
    return 1;
}

// --- CAD and FEM (plans/CAD_FEM_PLAN.md Part K.1) ---------------------------
//
// ONE C FUNCTION FOR ALL OF THEM, with the method name carried as an
// upvalue, because there is nothing per-method to write: every one takes
// a table, converts it to Json, calls the shared dispatch and converts
// the reply back. Writing thirty near-identical wrappers by hand would
// be thirty chances to bind the wrong name, and a new method in
// `cadfem::Methods()` would need one more.
//
// The Lua names are the method names with the dot replaced -- `cad.box`
// becomes `mep.cad_box` -- so anyone who has read the agent-RPC
// documentation can use the Lua surface without a second table to learn.
// THE SAME SESSION THE SOCKET USES, which it was not until Part L.0. A
// part built here is one `part.list` over the agent socket can see, and
// a result solved by an agent is one a Lua script in the same editor can
// probe. See cadfem::SharedSession.
cadfem::Session &LuaCadFemSession() { return cadfem::SharedSession(); }

int l_cad_fem_call(lua_State *L) {
    const char *method = lua_tostring(L, lua_upvalueindex(1));
    Json params = lua_isnoneornil(L, 1) ? Json::Object() : LuaToJson(L, 1);
    if (!params.is_object()) params = Json::Object();
    Json out;
    std::string error;
    if (!LuaCadFemSession().Call(method, params, &out, &error)) {
        // NIL PLUS A MESSAGE, not an error raised. That is this file's
        // convention for an operation that can legitimately fail on its
        // input -- mep.format_cpp and mep.format_python do the same --
        // and it lets a script try a boolean that may not intersect
        // without wrapping every call in pcall.
        lua_pushnil(L);
        lua_pushlstring(L, error.data(), error.size());
        return 2;
    }
    PushJsonNilNull(L, out);
    return 1;
}

// The Lua name for a method: `fem.solve` -> `fem_solve`.
std::string CadFemLuaName(const std::string &method) {
    std::string out = method;
    for (char &ch : out) {
        if (ch == '.') ch = '_';
    }
    return out;
}

const luaL_Reg kMepFuncs[] = {
    {"get_line", l_get_line},
    {"set_line", l_set_line},
    {"replace_lines", l_replace_lines},
    {"line_count", l_line_count},
    {"visual_selection", l_visual_selection},
    {"visual_range", l_visual_range},
    {"spell_ready", l_spell_ready},
    {"spell_bad", l_spell_bad},
    {"spell_suggest", l_spell_suggest},
    {"format_python", l_format_python},
    {"format_cpp", l_format_cpp},
    {"spell_add", l_spell_add},
    {"spell_wrong", l_spell_wrong},
    {"spell_enabled", l_spell_enabled},
    {"spell_fix_selection", l_spell_fix_selection},
    {"spell_fix_word", l_spell_fix_word},
    {"format_r", l_format_r},
    {"format_maxima", l_format_maxima},
    {"format_bash", l_format_bash},
    {"format_sql", l_format_sql},
    {"format_clojure", l_format_clojure},
    {"format_nix", l_format_nix},
    {"format_vb", l_format_vb},
    {"format_php", l_format_php},
    {"format_perl", l_format_perl},
    {"format_swift", l_format_swift},
    {"format_pascal", l_format_pascal},
    {"pl_dialect", l_pl_dialect},
    {"m_dialect", l_m_dialect},
    {"objc_header", l_objc_header},
    {"format_ocaml", l_format_ocaml},
    {"format_apl", l_format_apl},
    {"format_ruby", l_format_ruby},
    {"format_nim", l_format_nim},
    {"format_java", l_format_java},
    {"format_kotlin", l_format_kotlin},
    {"format_zig", l_format_zig},
    {"format_rust", l_format_rust},
    {"format_go", l_format_go},
    {"format_julia", l_format_julia},
    {"format_fish", l_format_fish},
    {"format_fortran", l_format_fortran},
    {"format_cobol", l_format_cobol},
    {"format_tcl", l_format_tcl},
    {"format_octave", l_format_octave},
    {"format_gap", l_format_gap},
    {"format_scheme", l_format_scheme},
    {"format_lua", l_format_lua},
    {"format_js", l_format_js},
    {"format_crystal", l_format_crystal},
    {"format_csharp", l_format_csharp},
    {"format_c", l_format_c},
    {"format_mepml", l_format_mepml},
    {"format_lisp", l_format_lisp},
    {"cursor", l_cursor},
    {"set_cursor", l_set_cursor},
    {"current_buffer", l_current_buffer},
    {"participant_set", l_participant_set},
    {"participant_clear", l_participant_clear},
    {"participants", l_participants},
    {"visual_change", l_visual_change},
    {"enter_normal", l_enter_normal},
    {"enter_insert", l_enter_insert},
    {"is_insert_mode", l_is_insert_mode},
    {"stt_set_recording", l_stt_set_recording},
    {"insert_text", l_insert_text},
    {"can_insert_text", l_can_insert_text},
    {"clipboard_get", l_clipboard_get},
    {"clipboard_set", l_clipboard_set},
    {"notify", l_notify},
    {"command", l_command},
    {"map", l_map},
    {"mapping_descriptions", l_mapping_descriptions},
    {"mod1_name", l_mod1_name},
    {"leader_bindings", l_leader_bindings},
    {"map_mod1", l_map_mod1},
    {"map_g", l_map_g},
    {"map_g_visual", l_map_g_visual},
    {"map_bracket_prev", l_map_bracket_prev},
    {"map_bracket_next", l_map_bracket_next},
    {"set_mod1", l_set_mod1},
    {"nav_pane", l_nav_pane},
    {"focus_top_left_pane", l_focus_top_left_pane},
    {"resize_pane", l_resize_pane},
    {"pane_set_share", l_pane_set_share},
    {"current_tab_id", l_current_tab_id},
    {"current_pane_id", l_current_pane_id},
    {"pane_focus", l_pane_focus},
    {"pane_split_bottom", l_pane_split_bottom},
    {"pane_split_left", l_pane_split_left},
    {"pane_split_right", l_pane_split_right},
    {"vsplit_right", l_vsplit_right},
    {"split_below", l_split_below},
    {"tab_new", l_tab_new},
    {"cmd", l_cmd},
    {"pdf_note_latex_done", l_pdf_note_latex_done},
    {"open", l_open},
    {"pick_pane_open", l_pick_pane_open},
    {"terminal_here", l_terminal_here},
    {"terminal_here_argv", l_terminal_here_argv},
    {"is_terminal_buffer", l_is_terminal_buffer},
    {"terminal_write", l_terminal_write},
    {"terminal_run_timer", l_terminal_run_timer},
    {"terminal_paste", l_terminal_paste},
    {"sidebar_default_cols", l_sidebar_default_cols},
    {"quit", l_quit},
    {"job_start", l_job_start},
    {"notebook_is_buffer", l_notebook_is_buffer},
    {"notebook_run_cell", l_notebook_run_cell},
    {"notebook_run_all", l_notebook_run_all},
    {"notebook_run_and_advance", l_notebook_run_and_advance},
    {"notebook_run_and_insert", l_notebook_run_and_insert},
    {"notebook_interrupt", l_notebook_interrupt},
    {"notebook_restart_kernel", l_notebook_restart_kernel},
    {"notebook_clear_outputs", l_notebook_clear_outputs},
    {"notebook_insert_cell", l_notebook_insert_cell},
    {"notebook_delete_cell", l_notebook_delete_cell},
    {"notebook_set_cell_type", l_notebook_set_cell_type},
    {"notebook_move_cell", l_notebook_move_cell},
    {"notebook_cell_index", l_notebook_cell_index},
    {"notebook_cell_count", l_notebook_cell_count},
    {"notebook_format", l_notebook_format},
    {"rmd_chunks", l_rmd_chunks},
    {"notebook_cell_type", l_notebook_cell_type},
    {"notebook_goto_cell", l_notebook_goto_cell},
    {"notebook_set_python", l_notebook_set_python},
    {"notebook_set_kernels", l_notebook_set_kernels},
    {"notebook_set_fig_path", l_notebook_set_fig_path},
    {"notebook_open_figure", l_notebook_open_figure},
    {"notebook_figure_path", l_notebook_figure_path},
    {"notebook_kernels", l_notebook_kernels},
    {"notebook_cell_kernel", l_notebook_cell_kernel},
    {"notebook_set_cell_kernel", l_notebook_set_cell_kernel},
    {"notebook_default_kernel", l_notebook_default_kernel},
    {"notebook_cell_language", l_notebook_cell_language},
    {"notebook_lsp_context", l_notebook_lsp_context},
    {"notebook_status", l_notebook_status},
    {"notebook_cell_outputs", l_notebook_cell_outputs},
    {"job_write", l_job_write},
    {"job_close_stdin", l_job_close_stdin},
    {"job_kill", l_job_kill},
    {"audio_record_start", l_audio_record_start},
    {"audio_record_stop", l_audio_record_stop},
    {"job_is_running", l_job_is_running},
    {"youtube_toggle", l_youtube_toggle},
    {"youtube_search", l_youtube_search},
    {"youtube_play", l_youtube_play},
    {"youtube_seek", l_youtube_seek},
    {"youtube_state", l_youtube_state},
    {"ui_input", l_ui_input},
    {"ui_confirm", l_ui_confirm},
    {"ui_select", l_ui_select},
    {"float_preview", l_float_preview},
    {"float_preview_title", l_float_preview_title},
    {"float_preview_close", l_float_preview_close},
    {"float_preview_set_text", l_float_preview_set_text},
    {"float_preview_leader_closed", l_float_preview_leader_closed},
    {"float_open", l_float_open},
    {"float_close", l_float_close},
    {"float_is_open", l_float_is_open},
    {"hover_show", l_hover_show},
    {"hover_text_width", l_hover_text_width},
    {"python_doc_format", l_python_doc_format},
    {"hover_close", l_hover_close},
    {"hover_is_open", l_hover_is_open},
    {"hover_focus_enter", l_hover_focus_enter},
    {"ns_create", l_ns_create},
    {"ns_clear", l_ns_clear},
    {"ns_decorations", l_ns_decorations},
    {"deco_add", l_deco_add},
    {"ts_captures", l_ts_captures},
    {"ts_fold_ranges", l_ts_fold_ranges},
    {"ts_structure", l_ts_structure},
    {"todo_scan_matches", l_todo_scan_matches},
    {"dap_toggle_breakpoint", l_dap_toggle_breakpoint},
    {"dap_breakpoint_lines", l_dap_breakpoint_lines},
    {"termsend_register", l_termsend_register},
    {"termsend_target", l_termsend_target},
    {"termsend_unregister", l_termsend_unregister},
    {"termsend_candidates", l_termsend_candidates},
    {"activity_todo_load", l_activity_todo_load},
    {"activity_todo_save", l_activity_todo_save},
    {"activity_todo_clock_status", l_activity_todo_clock_status},
    {"activity_todo_clock_start", l_activity_todo_clock_start},
    {"activity_todo_clock_stop", l_activity_todo_clock_stop},
    {"activity_todo_retitle", l_activity_todo_retitle},
    {"activity_todo_archive", l_activity_todo_archive},
    {"activity_todo_move", l_activity_todo_move},
    {"active_todo_set", l_active_todo_set},
    {"setenv", l_setenv},
    {"unsetenv", l_unsetenv},
    {"direnv_set_active", l_direnv_set_active},
    {"direnv_set_pending", l_direnv_set_pending},
    {"direnv_pending", l_direnv_pending},
    {"activity_test_failure_lines", l_activity_test_failure_lines},
    {"ctest_parse_list", l_ctest_parse_list},
    {"ctest_parse_line", l_ctest_parse_line},
    {"ctest_parse_output", l_ctest_parse_output},
    {"ctest_name_regex", l_ctest_name_regex},
    {"test_protocol_parse_line", l_test_protocol_parse_line},
    {"test_protocol_cases", l_test_protocol_cases},
    {"test_protocol_parse_output", l_test_protocol_parse_output},
    {"test_driver_path", l_test_driver_path},
    {"syntax_highlight_fallback", l_syntax_highlight_fallback},
    {"csv_highlight", l_csv_highlight},
    {"org_highlight_emphasis", l_org_highlight_emphasis},
    {"md_toggle_checkbox", l_md_toggle_checkbox},
    {"md_fold", l_md_fold},
    {"md_table_align", l_md_table_align},
    {"md_table_insert_row", l_md_table_insert_row},
    {"md_table_insert_col", l_md_table_insert_col},
    {"md_conceal_scan", l_md_conceal_scan},
    {"completion_scan_buffer_words", l_completion_scan_buffer_words},
    {"completion_path_prefix", l_completion_path_prefix},
    {"completion_rank", l_completion_rank},
    {"completion_invalidate", l_completion_invalidate},
    {"set_completion_keyword_triggers", l_set_completion_keyword_triggers},
    {"snippet_splice", l_snippet_splice},
    {"snippet_jump", l_snippet_jump},
    {"snippet_active", l_snippet_active},
    {"snippet_choice_cycle", l_snippet_choice_cycle},
    {"insert_typed_count", l_insert_typed_count},
    {"snippet_info", l_snippet_info},
    {"snippet_parse", l_snippet_parse},
    {"completion_state", l_completion_state},
    {"docs_signature_info", l_docs_signature_info},
    {"picker_preview_file", l_picker_preview_file},
    {"tree_build_rows", l_tree_build_rows},
    {"project_readme_path", l_project_readme_path},
    {"colorize", l_colorize},
    {"url_under_cursor", l_url_under_cursor},
    {"list_urls_scan", l_list_urls_scan},
    {"ansi_render", l_ansi_render},
    {"leetcode_html_to_text", l_leetcode_html_to_text},
    {"git_gutter_refresh_native", l_git_gutter_refresh_native},
    {"git_gutter_tick", l_git_gutter_tick},
    {"git_gutter_invalidate", l_git_gutter_invalidate},
    {"git_gutter_clear", l_git_gutter_clear},
    {"git_gutter_summary", l_git_gutter_summary},
    {"git_next_hunk_row", l_git_next_hunk_row},
    {"git_prev_hunk_row", l_git_prev_hunk_row},
    {"git_preview_hunk_text", l_git_preview_hunk_text},
    {"git_reset_hunk_native", l_git_reset_hunk_native},
    {"git_stage_hunk", l_git_stage_hunk},
    {"ts_apply_captures", l_ts_apply_captures},
    {"ts_highlight", l_ts_highlight},
    {"ts_highlight_buffer", l_ts_highlight_buffer},
    {"ts_highlight_mepml_buffer", l_ts_highlight_mepml_buffer},
    {"ts_highlight_async_ready", l_ts_highlight_async_ready},
    {"buffer_text", l_buffer_text},
    {"get_lines", l_get_lines},
    {"buffer_set_lines", l_buffer_set_lines},
    {"buffer_delete", l_buffer_delete},
    {"buffer_set_drag_resolver", l_buffer_set_drag_resolver},
    {"buffer_ns_clear", l_buffer_ns_clear},
    {"buffer_deco_add", l_buffer_deco_add},
    {"term_start", l_term_start},
    {"term_resize", l_term_resize},
    {"buffer_new", l_buffer_new},
    {"buffer_set_on_enter", l_buffer_set_on_enter},
    {"buffer_set_on_write", l_buffer_set_on_write},
    {"buffer_set_on_image_toggle", l_buffer_set_on_image_toggle},
    {"buffer_set_on_key", l_buffer_set_on_key},
    {"buffer_get_lines", l_buffer_get_lines},
    {"buffer_set_filename", l_buffer_set_filename},
    {"buffer_set_hide_line_numbers", l_buffer_set_hide_line_numbers},
    {"buffer_set_wrap", l_buffer_set_wrap},
    {"buffer_set_row_cursor", l_buffer_set_row_cursor},
    {"buffer_set_unlisted", l_buffer_set_unlisted},
    {"buffer_set_footer", l_buffer_set_footer},
    {"buffer_modified", l_buffer_modified},
    {"fold_create", l_fold_create},
    {"fold_clear_provider", l_fold_clear_provider},
    {"fold_toggle", l_fold_toggle},
    {"fold_list", l_fold_list},
    {"buf_set_image_row", l_buf_set_image_row},
    {"buf_clear_image_rows", l_buf_clear_image_rows},
    {"org_images_toggle", l_org_images_toggle},
    {"org_image_invalidate", l_org_image_invalidate},
    {"org_image_scan", l_org_image_scan},
    {"org_agenda_expand_glob", l_org_agenda_expand_glob},
    {"org_agenda_scan_lines", l_org_agenda_scan_lines},
    {"org_capture_expand_template", l_org_expand_capture_template},
    {"org_refile_move", l_org_refile_move},
    {"org_latex_scan_fragments", l_org_latex_scan_fragments},
    {"org_latex_scan_delta", l_org_latex_scan_delta},
    {"org_literal_spans", l_org_literal_spans},
    {"org_bib_parse_files", l_org_bib_parse_files},
    {"mepml_citations", l_mepml_citations},
    {"ref_data_dir", l_ref_data_dir},
    {"ref_path", l_ref_path},
    {"ref_scan_pdfs", l_ref_scan_pdfs},
    {"ref_write", l_ref_write},
    {"ref_open_file", l_ref_open_file},
    {"ref_can_insert", l_ref_can_insert},
    {"picker_selected_data", l_picker_selected_data},
    {"org_roam_files_in", l_org_roam_files_in},
    {"org_roam_title_of", l_org_roam_title_of},
    {"org_roam_ensure_id", l_org_roam_ensure_id},
    {"org_roam_find_backlink_lines", l_org_roam_find_backlink_lines},
    {"org_roam_parse_file_index", l_org_roam_parse_file_index},
    {"org_roam_slugify", l_org_roam_slugify},
    {"org_table_align", l_org_table_align},
    {"org_link_at_cursor", l_org_link_at_cursor},
    {"org_timestamp_insert", l_org_timestamp_insert},
    {"org_timestamp_shift", l_org_timestamp_shift},
    {"org_timestamp_at", l_org_timestamp_at},
    {"org_footnote_jump", l_org_footnote_jump},
    {"org_set_planning", l_org_set_planning},
    {"org_export_heading", l_org_export_heading},
    {"org_html_escape", l_org_html_escape},
    {"org_subtree_end_lines", l_org_subtree_end_lines},
    {"org_collect_macros", l_org_collect_macros},
    {"org_expand_macro_line", l_org_expand_macro_line},
    {"org_babel_format_literal", l_org_babel_format_literal},
    {"org_parse_vars", l_org_parse_vars},
    {"org_parse_results", l_org_parse_results},
    {"org_header_arg", l_org_header_arg},
    {"org_shell_expand", l_org_shell_expand},
    {"org_merge_header_args", l_org_merge_header_args},
    {"org_format_results", l_org_format_results},
    {"org_results_handling", l_org_results_handling},
    {"org_noweb_expand", l_org_noweb_expand},
    {"org_noweb_expands_in", l_org_noweb_expands_in},
    {"org_apply_block_switches", l_org_apply_block_switches},
    {"org_tangle_options", l_org_tangle_options},
    {"org_tangle_comment", l_org_tangle_comment},
    {"org_exports", l_org_exports},
    {"org_results_is_raw", l_org_results_is_raw},
    {"org_splice_results", l_org_splice_results},
    {"org_find_results", l_org_find_results},
    {"org_apply_export_gates", l_org_apply_export_gates},
    {"lsp_word_at_cursor", l_lsp_word_at_cursor},
    {"lsp_apply_text_edit", l_lsp_apply_text_edit},
    {"lsp_apply_edits_current_buffer", l_lsp_apply_edits_current_buffer},
    {"lsp_diag_wrap", l_lsp_diag_wrap},
    {"org_clock_in", l_org_clock_in},
    {"org_clock_out", l_org_clock_out},
    {"org_clock_table_items", l_org_clock_table_items},
    {"org_property_get", l_org_property_get},
    {"org_property_set", l_org_property_set},
    {"org_property_remove", l_org_property_remove},
    {"org_drill_grade", l_org_drill_grade},
    {"buf_set_latex_row", l_buf_set_latex_row},
    {"buf_clear_latex_rows", l_buf_clear_latex_rows},
    {"org_latex_toggle", l_org_latex_toggle},
    {"org_block_cards_toggle", l_org_block_cards_toggle},
    {"org_block_cards_visible", l_org_block_cards_visible},
    {"org_block_settings", l_org_block_settings},
    {"org_lsp_status_toggle", l_org_lsp_status_toggle},
    {"org_lsp_status_visible", l_org_lsp_status_visible},
    {"buf_set_org_lsp_status", l_buf_set_org_lsp_status},
    {"buf_clear_org_lsp_status", l_buf_clear_org_lsp_status},
    {"org_latex_visible", l_org_latex_visible},
    {"org_link_scan", l_org_link_scan},
    {"org_rescan_rows", l_org_rescan_rows},
    {"mepml_scan", l_mepml_scan},
    {"mepml_folds", l_mepml_folds},
    {"mepml_block_at", l_mepml_block_at},
    {"mepml_code_blocks", l_mepml_code_blocks},
    {"mepml_ts_code_blocks", l_mepml_ts_code_blocks},
    {"mepml_parse_ready", l_mepml_parse_ready},
    {"mepml_tables_stale", l_mepml_tables_stale},
    {"mepml_outline", l_mepml_outline},
    {"mepml_splice_results", l_mepml_splice_results},
    {"mepml_run_cache", l_mepml_run_cache},
    {"mepml_link_at", l_mepml_link_at},
    {"mepml_terminal_start", l_mepml_terminal_start},
    {"mepml_gui_start", l_mepml_gui_start},
    {"mepml_web_start", l_mepml_web_start},
    {"mepml_video_toggle", l_mepml_video_toggle},
    {"mepml_terminal_stop", l_mepml_terminal_stop},
    {"mepml_terminal_focus", l_mepml_terminal_focus},
    {"mepml_export_html", l_mepml_export_html},
    {"mepml_export", l_mepml_export},
    {"mepml_export_path", l_mepml_export_path},
    {"mepml_post_script", l_mepml_post_script},
    {"mepml_header_toggle", l_mepml_header_toggle},
    {"mepml_tab_cycle", l_mepml_tab_cycle},
    {"mepml_raw_toggle", l_mepml_raw_toggle},
    {"mepml_raw", l_mepml_raw},
    {"mepml_view_toggle", l_mepml_view_toggle},
    // (The same flag for every document format: Buffer::mepml_view.)
    {"doc_view_toggle", l_mepml_view_toggle},
    {"doc_view", l_mepml_view},
    {"html_view_toggle", l_html_view_toggle},
    {"svg_view_toggle", l_svg_view_toggle},
    {"mepml_view", l_mepml_view},
    {"mepml_present", l_mepml_present},
    {"mepml_present_stop", l_mepml_present_stop},
    {"mepml_present_goto", l_mepml_present_goto},
    {"mepml_present_caret", l_mepml_present_caret},
    {"mepml_present_info", l_mepml_present_info},
    {"mepml_present_warm", l_mepml_present_warm},
    {"math_render_fast", l_math_render_fast},
    {"pdf_rasterize", l_pdf_rasterize},
    {"tex_command", l_tex_command},
    {"tex_system_command_names", l_tex_system_command_names},
    {"tex_error_line", l_tex_error_line},
    {"mepml_import", l_mepml_import},
    {"mepml_convert_text", l_mepml_convert_text},
    {"mepml_diagnostics", l_mepml_diagnostics},
    {"org_table_auto_align", l_org_table_auto_align},
    {"org_conceal_toggle", l_org_conceal_toggle},
    {"org_conceal_visible", l_org_conceal_visible},
    {"org_heading_scale_toggle", l_org_heading_scale_toggle},
    {"org_plain_cursor_line_toggle", l_org_plain_cursor_line_toggle},
    {"org_plain_toggle", l_org_plain_toggle},
    {"org_plain_visible", l_org_plain_visible},
    {"org_plain_cursor_line_visible", l_org_plain_cursor_line_visible},
    {"org_latex_popup_toggle", l_org_latex_popup_toggle},
    {"org_latex_popup_visible", l_org_latex_popup_visible},
    {"mepml_alt_popup_toggle", l_mepml_alt_popup_toggle},
    {"mepml_alt_popup_visible", l_mepml_alt_popup_visible},
    {"org_table_wrap_scan", l_org_table_wrap_scan},
    {"org_table_wrap_stale", l_org_table_wrap_stale},
    {"org_table_wrap_toggle", l_org_table_wrap_toggle},
    {"buf_add_latex_inline", l_buf_add_latex_inline},
    {"buf_clear_latex_inline", l_buf_clear_latex_inline},
    {"buf_latex_inline_list", l_buf_latex_inline_list},
    {"buf_set_latex_preview", l_buf_set_latex_preview},
    {"buf_clear_latex_preview", l_buf_clear_latex_preview},
    {"font_size", l_font_size},
    {"image_size", l_image_size},
    {"image_set_nav", l_image_set_nav},
    {"image_set_return", l_image_set_return},
    {"image_set_theme", l_image_set_theme},
    {"image_get_theme", l_image_get_theme},
    {"sidebar_create", l_sidebar_create},
    {"sidebar_set_sections", l_sidebar_set_sections},
    {"sidebar_open", l_sidebar_open},
    {"sidebar_open_pane", l_sidebar_open_pane},
    {"sidebar_close", l_sidebar_close},
    {"sidebar_toggle", l_sidebar_toggle},
    {"sidebar_is_open", l_sidebar_is_open},
    {"sidebar_for_buffer", l_sidebar_for_buffer},
    {"buffer_on_screen", l_buffer_on_screen},
    {"sidebar_set_on_key", l_sidebar_set_on_key},
    {"sidebar_set_help", l_sidebar_set_help},
    {"sidebar_set_double_click", l_sidebar_set_double_click},
    {"sidebar_toggle_help", l_sidebar_toggle_help},
    {"sidebar_help_open", l_sidebar_help_open},
    {"sidebar_set_tabs", l_sidebar_set_tabs},
    {"sidebar_set_on_tab", l_sidebar_set_on_tab},
    {"sidebar_set_active_tab", l_sidebar_set_active_tab},
    {"sidebar_active_tab", l_sidebar_active_tab},
    {"sidebar_set_on_preview", l_sidebar_set_on_preview},
    {"sidebar_set_preview", l_sidebar_set_preview},
    {"sidebar_set_parent", l_sidebar_set_parent},
    {"file_preview_kind", l_file_preview_kind},
    {"file_preview_text", l_file_preview_text},
    {"file_preview_visual", l_file_preview_visual},
    {"file_preview_clear", l_file_preview_clear},
    {"sidebar_popout_toggle", l_sidebar_popout_toggle},
    {"pane_maximize_toggle", l_pane_maximize_toggle},
    {"notify_sidebar_id", l_notify_sidebar_id},
    {"notify_refresh_pane", l_notify_refresh_pane},
    {"notify_toast_level", l_notify_toast_level},
    {"notify_unread", l_notify_unread},
    {"sidebar_popout_open", l_sidebar_popout_open},
    {"sidebar_popout_close", l_sidebar_popout_close},
    {"sidebar_is_popout", l_sidebar_is_popout},
    {"read_lines", l_read_lines},
    {"sidebar_cursor", l_sidebar_cursor},
    {"sidebar_cursor_widget_id", l_sidebar_cursor_widget_id},
    {"sidebar_is_focused", l_sidebar_is_focused},
    {"sidebar_focus_row", l_sidebar_focus_row},
    {"picker_open", l_picker_open},
    {"picker_set_items", l_picker_set_items},
    {"picker_set_selected", l_picker_set_selected},
    {"picker_set_query", l_picker_set_query},
    {"picker_set_preview", l_picker_set_preview},
    {"picker_close", l_picker_close},
    {"picker_set_hint", l_picker_set_hint},
    {"picker_set_tabs", l_picker_set_tabs},
    {"picker_is_open", l_picker_is_open},
    {"roam_graph_open", l_roam_graph_open},
    {"roam_graph_close", l_roam_graph_close},
    {"fuzzy_score", l_fuzzy_score},
    {"buffer_list", l_buffer_list},
    {"buffer_switch", l_buffer_switch},
    {"buffer_open_beside", l_buffer_open_beside},
    {"buffer_filename", l_buffer_filename},
    {"buffer_count", l_buffer_count},
    {"pane_buffers", l_pane_buffers},
    {"pane_focus_buffer", l_pane_focus_buffer},
    {"jump_to_buffer", l_jump_to_buffer},
    {"reveal_buffer", l_reveal_buffer},
    {"buffer_workspace", l_buffer_workspace},
    {"buffer_valid", l_buffer_valid},
    {"terminal_info", l_terminal_info},
    {"buffer_cursor_row", l_buffer_cursor_row},
    {"buffer_text_cols", l_buffer_text_cols},
    {"command_names", l_command_names},
    {"colorscheme", l_colorscheme},
    {"theme_names", l_theme_names},
    {"current_theme", l_current_theme},
    {"icon_for_file", l_icon_for_file},
    {"hl_for_file", l_hl_for_file},
    {"set_leader", l_set_leader},
    {"leader_map", l_leader_map},
    {"leader_group", l_leader_group},
    {"set_statusline", l_set_statusline},
    {"set_winbar_click", l_set_winbar_click},
    {"scratch", l_scratch},
    {"toggle_zen", l_toggle_zen},
    {"menubar_toggle", l_menubar_toggle},
    {"sidebars_toggle", l_sidebars_toggle},
    {"sidebars_hidden", l_sidebars_hidden},
    {"titlebar_supported", l_titlebar_supported},
    {"titlebar_visible", l_titlebar_visible},
    {"titlebar_set_visible", l_titlebar_set_visible},
    {"border_toggle", l_border_toggle},
    {"tabbar_toggle", l_tabbar_toggle},
    {"tabbar_set_visible", l_tabbar_set_visible},
    {"tabbar_visible", l_tabbar_visible},
    {"statusbar_toggle", l_statusbar_toggle},
    {"statusbar_set_visible", l_statusbar_set_visible},
    {"statusbar_visible", l_statusbar_visible},
    {"panebar_toggle", l_panebar_toggle},
    {"panebar_set_visible", l_panebar_set_visible},
    {"panebar_visible", l_panebar_visible},
    {"menubar_set_visible", l_menubar_set_visible},
    {"menubar_visible", l_menubar_visible},
    {"menubar_tap_toggle_set", l_menubar_tap_toggle_set},
    {"menubar_tap_toggle_enabled", l_menubar_tap_toggle_enabled},
    {"sheet_next", l_sheet_next},
    {"sheet_sort", l_sheet_sort},
    {"sheet_sort_clear", l_sheet_sort_clear},
    {"sheet_filter", l_sheet_filter},
    {"sheet_filter_clear", l_sheet_filter_clear},
    {"sheet_freeze", l_sheet_freeze},
    {"sheet_zoom", l_sheet_zoom},
    {"sheet_zoom_reset", l_sheet_zoom_reset},
    {"sheet_autofit", l_sheet_autofit},
    {"sheet_fit_rows", l_sheet_fit_rows},
    {"sheet_wrap", l_sheet_wrap},
    {"sheet_toggle_text", l_sheet_toggle_text},
    {"sheet_resize_step", l_sheet_resize_step},
    {"sheet_col_width", l_sheet_col_width},
    {"sheet_row_height", l_sheet_row_height},
    {"sheet_stats", l_sheet_stats},
    {"sheet_find", l_sheet_find},
    {"sheet_apply", l_sheet_apply},
    {"sheet_info", l_sheet_info},
    {"sheet_cell", l_sheet_cell},
    {"pres_info", l_pres_info},
    {"pres_new", l_pres_new},
    {"pres_goto", l_pres_goto},
    {"pres_select", l_pres_select},
    {"pres_add_slide", l_pres_add_slide},
    {"pres_delete_slide", l_pres_delete_slide},
    {"pres_add_shape", l_pres_add_shape},
    {"pres_delete_shape", l_pres_delete_shape},
    {"pres_set_text", l_pres_set_text},
    {"pres_set_geometry", l_pres_set_geometry},
    {"pres_style", l_pres_style},
    {"pres_font_size", l_pres_font_size},
    {"pres_align", l_pres_align},
    {"pres_color", l_pres_color},
    {"pres_undo", l_pres_undo},
    {"pres_math", l_pres_math},
    {"pres_theme", l_pres_theme},
    {"pres_redo", l_pres_redo},
    {"sheet_prev", l_sheet_prev},
    {"on_frame", l_on_frame},
    {"buffer_change_epoch", l_buffer_change_epoch},
    {"buffer_save_epoch", l_buffer_save_epoch},
    {"now", l_now},
    {"clock", l_clock},
    {"in_mathzone", l_in_mathzone},
    {"frame_stats", l_frame_stats},
    {"hook_profile", l_hook_profile},
    {"hook_stats", l_hook_stats},
    {"cpu_count", l_cpu_count},
    {"list_dir", l_list_dir},
    {"is_image_path", l_is_image_path},
    {"fs_mkdir", l_fs_mkdir},
    {"fs_mkdirp", l_fs_mkdirp},
    {"fs_exists", l_fs_exists},
    {"fs_mtime", l_fs_mtime},
    {"fs_chmod", l_fs_chmod},
    {"fs_create_file", l_fs_create_file},
    {"fs_rename", l_fs_rename},
    {"fs_delete", l_fs_delete},
    {"fs_copy", l_fs_copy},
    {"fs_image_stamps", l_fs_image_stamps},
    {"project_list", l_project_list},
    {"project_add", l_project_add},
    {"project_remove", l_project_remove},
    {"babel_cache_load", l_babel_cache_load},
    {"babel_cache_save", l_babel_cache_save},
    {"run_config_load", l_run_config_load},
    {"run_config_save", l_run_config_save},
    {"settings_open", l_settings_open},
    {"set_option", l_set_option},
    {"settings_load", l_settings_load},
    {"settings_save", l_settings_save},
    {"settings_path", l_settings_path},
    {"chdir", l_chdir},
    {"getcwd", l_getcwd},
    {"workspace_list", l_workspace_list},
    {"workspace_current", l_workspace_current},
    {"workspace_root", l_workspace_root},
    {"bundled_help_root", l_bundled_help_root},
    {"bundled_tool", l_bundled_tool},
    {"workspace_new", l_workspace_new},
    {"workspace_switch", l_workspace_switch},
    {"workspace_delete", l_workspace_delete},
    {"workspace_reset", l_workspace_reset},
    {"workspace_rename", l_workspace_rename},
    {"workspace_next", l_workspace_next},
    {"workspace_previous", l_workspace_previous},
    {"workspace_change_epoch", l_workspace_change_epoch},
    {"workspace_adopt", l_workspace_adopt},
    {"workspace_prune", l_workspace_prune},
    {"workspace_set_worktree_dir", l_workspace_set_worktree_dir},
    {"workspace_set_restore", l_workspace_set_restore},
    {"workspace_set_restore_layouts", l_workspace_set_restore_layouts},
    {"model3d_set_blend_importer", l_model3d_set_blend_importer},
    {"workspace_set_git_dirty", l_workspace_set_git_dirty},
    {"workspace_state_save", l_workspace_state_save},
    {"workspace_state_restore", l_workspace_state_restore},
    {"project_load", l_project_load},
    {"project_current", l_project_current},
    {"project_loaded_list", l_project_loaded_list},
    {"project_switch", l_project_switch},
    {"project_close", l_project_close},
    {"project_next", l_project_next},
    {"project_previous", l_project_previous},
    {"diff_lines", l_diff_lines},
    {"filename", l_filename},
    {"html_open", l_html_open},
    {"http_get", l_http_get},
    {"http_serve", l_http_serve},
    {"http_stop", l_http_stop},
    {"http_servers", l_http_servers},
    {"url_normalize", l_url_normalize},
    {"browser_open", l_browser_open},
    {"browser", l_browser},
    {"browser_url", l_browser_url},
    {"url_resolve", l_url_resolve},
    {"html_title", l_html_title},
    {"html_source_lines", l_html_source_lines},
    {"html_scroll_to", l_html_scroll_to},
    {"html_settle", l_html_settle},
    {"html_omnibar_edit", l_html_omnibar_edit},
    {"html_current_origin", l_html_current_origin},
    {"html_reload", l_html_reload},
    {"html_navigate", l_html_navigate},
    {"pdf_reload", l_pdf_reload},
    {"is_pdf_buffer", l_is_pdf_buffer},
    {"pdf_outline", l_pdf_outline},
    {"a11y", l_a11y},
    {"pdf_goto_page", l_pdf_goto_page},
    {"pdf_find", l_pdf_find},
    {"pdf_preview_match", l_pdf_preview_match},
    {"pdf_goto_match", l_pdf_goto_match},
    {"html_find", l_html_find},
    {"html_preview_match", l_html_preview_match},
    {"html_goto_match", l_html_goto_match},
    {"html_search", l_html_search},
    {"pdf_fit_page", l_pdf_fit_page},
    {"pdf_current_page", l_pdf_current_page},
    {"pdf_selection", l_pdf_selection},
    {"pdf_caret", l_pdf_caret},
    {"pdf_caret_keys", l_pdf_caret_keys},
    {"pdf_page_text", l_pdf_page_text},
    {"pdf_page_png", l_pdf_page_png},
    {"pdf_page_text_quality", l_pdf_page_text_quality},
    {"pdf_yank", l_pdf_yank},
    {"office_reload", l_office_reload},
    {"office_theme", l_office_theme},
    {"doc_export_html_to_latex", l_doc_export_html_to_latex},
    {"doc_export_html_to_odt", l_doc_export_html_to_odt},
    {"set_completion_source", l_set_completion_source},
    {"set_completion_accept_hook", l_set_completion_accept_hook},
    {"set_completion_resolve_hook", l_set_completion_resolve_hook},
    {"set_insert_tab_hook", l_set_insert_tab_hook},
    {"set_inline_suggestion", l_set_inline_suggestion},
    {"clear_inline_suggestion", l_clear_inline_suggestion},
    {"inline_suggestion", l_inline_suggestion},
    {"accept_inline_suggestion", l_accept_inline_suggestion},
    {"set_inline_suggestion_accept_hook", l_set_inline_suggestion_accept_hook},
    {"set_on_directory_open", l_set_on_directory_open},
    {"set_on_quit_unsaved", l_set_on_quit_unsaved},
    {"unsaved_buffers", l_unsaved_buffers},
    {"buffer_save", l_buffer_save},
    {"buffer_changed_on_disk", l_buffer_changed_on_disk},
    {"buffer_reload", l_buffer_reload},
    {"reload_changed_buffers", l_reload_changed_buffers},
    {"read_disk_lines", l_read_disk_lines},
    {"lsp_start", l_lsp_start},
    {"lsp_request", l_lsp_request},
    {"lsp_symbols_flatten", l_lsp_symbols_flatten},
    {"lsp_notify", l_lsp_notify},
    {"lsp_write_pending", l_lsp_write_pending},
    {"lsp_on_notification", l_lsp_on_notification},
    {"lsp_on_request", l_lsp_on_request},
    {"lsp_connect", l_lsp_connect},
    {"lsp_stop", l_lsp_stop},
    {"lsp_is_running", l_lsp_is_running},
    {"hint_jump", l_hint_jump},
    {"quick_jump", l_quick_jump},
    {"quick_jump_matches", l_quick_jump_matches},
    {"quick_jump_pick", l_quick_jump_pick},
    {"platform", l_platform},
    {"defer", l_defer},
    {"native_file_dialog", l_native_file_dialog},
    {"pane_open", l_pane_open},
    {"pane_next_buffer", l_pane_next_buffer},
    {"pane_prev_buffer", l_pane_prev_buffer},
    {"pane_close_buffer", l_pane_close_buffer},
    {"pane_move_buffer", l_pane_move_buffer},
    {"pane_reorder_buffer", l_pane_reorder_buffer},
    {"swap_pane", l_swap_pane},
    {"layout", l_layout},
    {"cad_new", l_cad_new},
    {"cad_open", l_cad_open},
    {"cad_save", l_cad_save},
    {"cad_rebuild", l_cad_rebuild},
    {"cad_add_sketch", l_cad_add_sketch},
    {"cad_add_extrude", l_cad_add_extrude},
    {"cad_add_revolve", l_cad_add_revolve},
    {"cad_set", l_cad_set},
    {"cad_suppress", l_cad_suppress},
    {"cad_remove", l_cad_remove},
    {"cad_select", l_cad_select},
    {"cad_export", l_cad_export},
    {"cad_view", l_cad_view},
    {"view_new", l_view_new},
    {"view_current", l_view_current},
    {"view_clear", l_view_clear},
    {"view_time_range", l_view_time_range},
    {"view_time", l_view_time},
    {"view_play", l_view_play},
    {"view_on_frame", l_view_on_frame},
    {"view_camera", l_view_camera},
    {"view_frame_all", l_view_frame_all},
    {"view_caption", l_view_caption},
    {"view_add_part", l_view_add_part},
    {"view_add_result", l_view_add_result},
    {"view_add_mode", l_view_add_mode},
    {"view_add_mesh", l_view_add_mesh},
    {"view_add_line", l_view_add_line},
    {"view_add_point", l_view_add_point},
    {"view_add_label", l_view_add_label},
    {"view_info", l_view_info},
    {"cad_orbit", l_cad_orbit},
    {"cad_zoom", l_cad_zoom},
    {"cad_frame_all", l_cad_frame_all},
    {"cad_info", l_cad_info},
    {"sketch_new", l_sketch_new},
    {"sketch_add_point", l_sketch_add_point},
    {"sketch_add_line", l_sketch_add_line},
    {"sketch_add_line_from_points", l_sketch_add_line_from_points},
    {"sketch_add_arc", l_sketch_add_arc},
    {"sketch_add_circle", l_sketch_add_circle},
    {"sketch_add_ellipse", l_sketch_add_ellipse},
    {"sketch_add_rectangle", l_sketch_add_rectangle},
    {"sketch_constrain", l_sketch_constrain},
    {"sketch_remove_constraint", l_sketch_remove_constraint},
    {"sketch_delete_entity", l_sketch_delete_entity},
    {"sketch_set_point", l_sketch_set_point},
    {"sketch_set_point_fixed", l_sketch_set_point_fixed},
    {"sketch_set_construction", l_sketch_set_construction},
    {"sketch_set_constraint_value", l_sketch_set_constraint_value},
    {"sketch_drag_point", l_sketch_drag_point},
    {"sketch_select", l_sketch_select},
    {"sketch_selection", l_sketch_selection},
    {"sketch_solve", l_sketch_solve},
    {"sketch_list", l_sketch_list},
    {"sketch_profiles", l_sketch_profiles},
    {"model_new", l_model_new},
    {"model_list_objects", l_model_list_objects},
    {"model_scene_stats", l_model_scene_stats},
    {"model_primitive_info", l_model_primitive_info},
    {"model_add_primitive", l_model_add_primitive},
    {"model_delete_object", l_model_delete_object},
    {"model_duplicate_object", l_model_duplicate_object},
    {"model_set_transform", l_model_set_transform},
    {"model_set_material", l_model_set_material},
    {"model_set_texture", l_model_set_texture},
    {"model_rename_object", l_model_rename_object},
    {"model_set_visible", l_model_set_visible},
    {"model_select", l_model_select},
    {"model_get_selection", l_model_get_selection},
    {"model_camera_set", l_model_camera_set},
    {"model_camera_get", l_model_camera_get},
    {"model_undo", l_model_undo},
    {"model_redo", l_model_redo},
    {"model_set_view", l_model_set_view},
    {"model_frame_all", l_model_frame_all},
    {"model_set_transforms", l_model_set_transforms},
    {"model_set_materials", l_model_set_materials},
    {"model_delete_objects", l_model_delete_objects},
    {"model_duplicate_mirrored", l_model_duplicate_mirrored},
    {"model_radial_array", l_model_radial_array},
    {"model_group_objects", l_model_group_objects},
    {"model_set_parent", l_model_set_parent},
    {"model_list_vertices", l_model_list_vertices},
    {"model_list_triangles", l_model_list_triangles},
    {"model_set_vertex_position", l_model_set_vertex_position},
    {"model_delete_vertices", l_model_delete_vertices},
    {"model_merge_vertices", l_model_merge_vertices},
    {"model_recalculate_normals", l_model_recalculate_normals},
    {"model_subdivide_faces", l_model_subdivide_faces},
    {"model_extrude_faces", l_model_extrude_faces},
    {"model_dissolve_vertex", l_model_dissolve_vertex},
    {"model_inset_faces", l_model_inset_faces},
    {"model_add_vertex", l_model_add_vertex},
    {"model_make_face", l_model_make_face},
    {"model_merge_by_distance", l_model_merge_by_distance},
    {"model_flip_normals", l_model_flip_normals},
    {nullptr, nullptr},
};

}  // namespace

LuaEnv::LuaEnv(Editor *editor) : editor_(editor) {
    L_ = luaL_newstate();
    luaL_openlibs(L_);

    lua_pushlightuserdata(L_, editor_);
    lua_setfield(L_, LUA_REGISTRYINDEX, kEditorRegistryKey);
    lua_pushlightuserdata(L_, this);
    lua_setfield(L_, LUA_REGISTRYINDEX, kLuaEnvRegistryKey);

    luaL_newlib(L_, kMepFuncs);
    // Part K.1's bindings, generated from the one method table rather
    // than listed in kMepFuncs above -- so `mep.cad_*` and `mep.fem_*`
    // cannot fall out of step with the agent-RPC and MCP surfaces, which
    // are generated from the same place.
    for (const cadfem::Method &method : cadfem::Methods()) {
        lua_pushstring(L_, method.name);
        lua_pushcclosure(L_, l_cad_fem_call, 1);
        lua_setfield(L_, -2, CadFemLuaName(method.name).c_str());
    }
    // A comparable sentinel for JSON `null` (Phase 20 LSP): PushJson uses
    // the same lightuserdata value, so Lua code can tell an explicit null
    // field apart from an absent one (`result == mep.json_null`) -- Lua's
    // own `nil` can't be stored as a table value, so it can't serve as
    // that sentinel itself.
    lua_pushlightuserdata(L_, kJsonNullSentinel);
    lua_setfield(L_, -2, "json_null");
    // ...and one for the empty JSON array, for the same reason an empty
    // Lua table can't stand in for it -- see kJsonEmptyArraySentinel.
    lua_pushlightuserdata(L_, kJsonEmptyArraySentinel);
    lua_setfield(L_, -2, "json_empty_array");
    // mep.git: the in-house git (src/git/, DEPENDENCY_REMOVAL_PLAN.md Phase 4).
    lua_newtable(L_);
    lua_pushcfunction(L_, l_git_run);
    lua_setfield(L_, -2, "run");
    lua_pushcfunction(L_, l_git_supported);
    lua_setfield(L_, -2, "supported");
    lua_pushcfunction(L_, l_git_use_cli);
    lua_setfield(L_, -2, "use_cli");
    lua_pushcfunction(L_, l_git_toplevel);
    lua_setfield(L_, -2, "toplevel");
    lua_pushcfunction(L_, l_git_status);
    lua_setfield(L_, -2, "status");
    lua_pushcfunction(L_, l_git_log);
    lua_setfield(L_, -2, "log");
    lua_setfield(L_, -2, "git");
    lua_setglobal(L_, "mep");

    lua_pushcfunction(L_, l_print);
    lua_setglobal(L_, "print");

    // Org-mode "Phase Org-0" primitives (LUA_TO_CPP_PLAN.md): registered
    // as bare globals, matching the exact names kBuiltinOrg's own
    // (removed) Lua implementations used -- every one of the ~80 call
    // sites across the org-mode cluster (main.cpp) keeps working
    // unchanged, since Lua globals (unlike locals) persist across every
    // separately-compiled DoString chunk this file's kBuiltin* strings
    // run through. Registered here, before any of them load.
    lua_pushcfunction(L_, l_org_parse_headline_global);
    lua_setglobal(L_, "mep_org_parse_headline");
    lua_pushcfunction(L_, l_org_current_headline_row_global);
    lua_setglobal(L_, "mep_org_current_headline_row");
    lua_pushcfunction(L_, l_org_subtree_end_global);
    lua_setglobal(L_, "mep_org_subtree_end");

    // mep_lsp_filetype/mep_lsp_abspath (LUA_TO_CPP_PLAN.md Phase 5 side
    // quest): pure string utilities historically defined inside
    // kBuiltinLsp, but used pervasively outside the LSP cluster itself
    // (org images/babel/polyglot/export/roam, ...). See LspFiletype/
    // LspAbspath's own comment (editor.h) for why these -- and only
    // these two -- are safe to port ahead of the rest of LSP. Bare
    // globals, same reason as the Org-0 primitives above.
    lua_pushcfunction(L_, l_lsp_filetype_global);
    lua_setglobal(L_, "mep_lsp_filetype");
    lua_pushcfunction(L_, l_lsp_abspath_global);
    lua_setglobal(L_, "mep_lsp_abspath");

    // mep_org_resolve_path (LUA_TO_CPP_PLAN.md Phase 5): kBuiltinOrgImages
    // and kBuiltinOrgBabel (two separate DoString chunks) both call this
    // by its bare-global name. Registered here for the same reason as
    // the other bare globals above.
    lua_pushcfunction(L_, l_org_resolve_path_global);
    lua_setglobal(L_, "mep_org_resolve_path");

    // mep_org_doc_dir: the directory half of the same rule -- every org
    // path (image link, :file/:dir target, #+INCLUDE:, export output)
    // resolves against the document's own location, never mep's cwd.
    lua_pushcfunction(L_, l_org_doc_dir_global);
    lua_setglobal(L_, "mep_org_doc_dir");
    lua_pushcfunction(L_, l_org_doc_base_global);
    lua_setglobal(L_, "mep_org_doc_base");

    // mep_org_bib_cite_at_cursor (LUA_TO_CPP_PLAN.md Phase 5):
    // kBuiltinOrgBib and kBuiltinOrgLinks (two separate DoString chunks)
    // both call this by its bare-global name. Registered here for the
    // same reason as the other bare globals above.
    lua_pushcfunction(L_, l_org_bib_cite_at_cursor_global);
    lua_setglobal(L_, "mep_org_bib_cite_at_cursor");

    // mep_org_src_block_at (LUA_TO_CPP_PLAN.md Phase 5): kBuiltinOrgBabel
    // and kBuiltinOrgPolyglot (two separate DoString chunks) both call
    // this by its bare-global name. Registered here for the same reason
    // as the other bare globals above.
    lua_pushcfunction(L_, l_org_src_block_at_global);
    lua_setglobal(L_, "mep_org_src_block_at");
    lua_pushcfunction(L_, l_org_babel_should_wrap_main_global);
    lua_setglobal(L_, "mep_org_babel_should_wrap_main");

    // mep_ai_json_encode/mep_ai_json_decode (LUA_TO_CPP_PLAN.md Phase AI):
    // kBuiltinAi and kBuiltinLeetcode (two separate DoString chunks) both
    // call these by their bare-global names.
    lua_pushcfunction(L_, l_ai_json_encode_global);
    lua_setglobal(L_, "mep_ai_json_encode");
    lua_pushcfunction(L_, l_ai_json_decode_global);
    lua_setglobal(L_, "mep_ai_json_decode");
}

LuaEnv::~LuaEnv() {
    if (L_) lua_close(L_);
}

bool LuaEnv::DoString(const std::string &code) {
    if (luaL_dostring(L_, code.c_str()) != LUA_OK) {
        const char *msg = lua_tostring(L_, -1);
        if (editor_) editor_->SetStatusMessage(std::string("Lua error: ") + (msg ? msg : "?"));
        lua_pop(L_, 1);
        return false;
    }
    return true;
}

bool LuaEnv::DoFile(const std::string &path) {
    if (luaL_dofile(L_, path.c_str()) != LUA_OK) {
        const char *msg = lua_tostring(L_, -1);
        if (editor_) editor_->SetStatusMessage(std::string("Lua error: ") + (msg ? msg : "?"));
        lua_pop(L_, 1);
        return false;
    }
    return true;
}

bool LuaEnv::CallRefForHandled(int ref) {
    if (ref == LUA_NOREF || ref == LUA_REFNIL || ref == 0) return true;
    lua_rawgeti(L_, LUA_REGISTRYINDEX, ref);
    if (lua_pcall(L_, 0, 1, 0) != LUA_OK) {
        const char *msg = lua_tostring(L_, -1);
        if (editor_) editor_->SetStatusMessage(std::string("Lua error: ") + (msg ? msg : "?"));
        lua_pop(L_, 1);
        return true;
    }
    const bool declined = lua_isboolean(L_, -1) && !lua_toboolean(L_, -1);
    lua_pop(L_, 1);
    return !declined;
}

bool LuaEnv::CallWriteHook(int ref) {
    lua_rawgeti(L_, LUA_REGISTRYINDEX, ref);
    if (lua_pcall(L_, 0, 1, 0) != LUA_OK) {
        const char *msg = lua_tostring(L_, -1);
        if (editor_) editor_->SetStatusMessage(std::string("Lua error: ") + (msg ? msg : "?"));
        lua_pop(L_, 1);
        return false;
    }
    const bool saved = !lua_isboolean(L_, -1) || lua_toboolean(L_, -1);
    lua_pop(L_, 1);
    return saved;
}

void LuaEnv::CallRef(int ref) {
    // The same guard every CallRefWith* below has, and this one was missing
    // it. RefField hands back LUA_NOREF (-2) for an absent callback, so a
    // caller that only checked `ref != 0` -- ActivateSidebarLine did --
    // reached here with -2, lua_rawgeti pushed nil, and the user got
    // "Lua error: attempt to call a nil value" for pressing Enter on a
    // sidebar row that simply has no on_click. Nothing to call is not an
    // error.
    if (ref == LUA_NOREF || ref == LUA_REFNIL || ref == 0) return;
    lua_rawgeti(L_, LUA_REGISTRYINDEX, ref);
    if (lua_pcall(L_, 0, 0, 0) != LUA_OK) {
        const char *msg = lua_tostring(L_, -1);
        if (editor_) editor_->SetStatusMessage(std::string("Lua error: ") + (msg ? msg : "?"));
        lua_pop(L_, 1);
    }
}

bool LuaEnv::CallRefWithNumber(int ref, double arg, std::string *out_error) {
    if (out_error != nullptr) out_error->clear();
    if (ref == LUA_NOREF || ref == LUA_REFNIL) return false;
    lua_rawgeti(L_, LUA_REGISTRYINDEX, ref);
    lua_pushnumber(L_, arg);
    if (lua_pcall(L_, 1, 0, 0) != LUA_OK) {
        const char *msg = lua_tostring(L_, -1);
        if (out_error != nullptr) *out_error = msg != nullptr ? msg : "?";
        lua_pop(L_, 1);
        return false;
    }
    return true;
}

void LuaEnv::CallRefWithString(int ref, const std::string &arg) {
    if (ref == LUA_NOREF || ref == LUA_REFNIL) return;
    lua_rawgeti(L_, LUA_REGISTRYINDEX, ref);
    lua_pushlstring(L_, arg.data(), arg.size());
    if (lua_pcall(L_, 1, 0, 0) != LUA_OK) {
        const char *msg = lua_tostring(L_, -1);
        if (editor_) editor_->SetStatusMessage(std::string("Lua error: ") + (msg ? msg : "?"));
        lua_pop(L_, 1);
    }
}

void LuaEnv::CallGlobal3Strings(const char *fn, const std::string &a, const std::string &b,
                                const std::string &c) {
    lua_getglobal(L_, fn);
    if (!lua_isfunction(L_, -1)) {
        lua_pop(L_, 1);
        return;
    }
    lua_pushlstring(L_, a.data(), a.size());
    lua_pushlstring(L_, b.data(), b.size());
    lua_pushlstring(L_, c.data(), c.size());
    if (lua_pcall(L_, 3, 0, 0) != LUA_OK) {
        const char *msg = lua_tostring(L_, -1);
        if (editor_) editor_->SetStatusMessage(std::string("Lua error: ") + (msg ? msg : "?"));
        lua_pop(L_, 1);
    }
}

void LuaEnv::CallRefWith2Strings(int ref, const std::string &a, const std::string &b) {
    if (ref == LUA_NOREF || ref == LUA_REFNIL) return;
    lua_rawgeti(L_, LUA_REGISTRYINDEX, ref);
    lua_pushlstring(L_, a.data(), a.size());
    lua_pushlstring(L_, b.data(), b.size());
    if (lua_pcall(L_, 2, 0, 0) != LUA_OK) {
        const char *msg = lua_tostring(L_, -1);
        if (editor_) editor_->SetStatusMessage(std::string("Lua error: ") + (msg ? msg : "?"));
        lua_pop(L_, 1);
    }
}

void LuaEnv::CallRefWith2StringsAndBool(int ref, const std::string &a, const std::string &b, bool c) {
    if (ref == LUA_NOREF || ref == LUA_REFNIL) return;
    lua_rawgeti(L_, LUA_REGISTRYINDEX, ref);
    lua_pushlstring(L_, a.data(), a.size());
    lua_pushlstring(L_, b.data(), b.size());
    lua_pushboolean(L_, c ? 1 : 0);
    if (lua_pcall(L_, 3, 0, 0) != LUA_OK) {
        const char *msg = lua_tostring(L_, -1);
        if (editor_) editor_->SetStatusMessage(std::string("Lua error: ") + (msg ? msg : "?"));
        lua_pop(L_, 1);
    }
}

bool LuaEnv::HasGlobalFunction(const char *fn) {
    lua_getglobal(L_, fn);
    const bool is_fn = lua_isfunction(L_, -1);
    lua_pop(L_, 1);
    return is_fn;
}

void LuaEnv::CallGlobal2Strings(const char *fn, const std::string &a, const std::string &b) {
    lua_getglobal(L_, fn);
    if (!lua_isfunction(L_, -1)) {
        lua_pop(L_, 1);
        return;
    }
    lua_pushlstring(L_, a.data(), a.size());
    lua_pushlstring(L_, b.data(), b.size());
    if (lua_pcall(L_, 2, 0, 0) != LUA_OK) {
        const char *msg = lua_tostring(L_, -1);
        if (editor_) editor_->SetStatusMessage(std::string("Lua error: ") + (msg ? msg : "?"));
        lua_pop(L_, 1);
    }
}

void LuaEnv::CallRefWithInt(int ref, long long arg) {
    if (ref == LUA_NOREF || ref == LUA_REFNIL) return;
    lua_rawgeti(L_, LUA_REGISTRYINDEX, ref);
    lua_pushinteger(L_, arg);
    if (lua_pcall(L_, 1, 0, 0) != LUA_OK) {
        const char *msg = lua_tostring(L_, -1);
        if (editor_) editor_->SetStatusMessage(std::string("Lua error: ") + (msg ? msg : "?"));
        lua_pop(L_, 1);
    }
}

void LuaEnv::CallRefWithBool(int ref, bool arg) {
    if (ref == LUA_NOREF || ref == LUA_REFNIL) return;
    lua_rawgeti(L_, LUA_REGISTRYINDEX, ref);
    lua_pushboolean(L_, arg);
    if (lua_pcall(L_, 1, 0, 0) != LUA_OK) {
        const char *msg = lua_tostring(L_, -1);
        if (editor_) editor_->SetStatusMessage(std::string("Lua error: ") + (msg ? msg : "?"));
        lua_pop(L_, 1);
    }
}

void LuaEnv::CallRefWithJson(int ref, const Json &arg) {
    if (ref == LUA_NOREF || ref == LUA_REFNIL || ref == 0) return;
    lua_rawgeti(L_, LUA_REGISTRYINDEX, ref);
    PushJson(L_, arg);
    if (lua_pcall(L_, 1, 0, 0) != LUA_OK) {
        const char *msg = lua_tostring(L_, -1);
        if (editor_) editor_->SetStatusMessage(std::string("Lua error: ") + (msg ? msg : "?"));
        lua_pop(L_, 1);
    }
}

Json LuaEnv::CallRefWithJsonReturningJson(int ref, const Json &arg) {
    if (ref == LUA_NOREF || ref == LUA_REFNIL || ref == 0) return Json::Object();
    lua_rawgeti(L_, LUA_REGISTRYINDEX, ref);
    PushJson(L_, arg);
    if (lua_pcall(L_, 1, 1, 0) != LUA_OK) {
        const char *msg = lua_tostring(L_, -1);
        if (editor_) editor_->SetStatusMessage(std::string("Lua error: ") + (msg ? msg : "?"));
        lua_pop(L_, 1);
        return Json::Object();
    }
    Json result = lua_isnoneornil(L_, -1) ? Json::Object() : LuaToJson(L_, -1);
    lua_pop(L_, 1);
    return result;
}

bool LuaEnv::CallRefWithStringForStrings(int ref, const std::string &arg, std::vector<std::string> *out) {
    if (ref == LUA_NOREF || ref == LUA_REFNIL || ref == 0) return false;
    lua_rawgeti(L_, LUA_REGISTRYINDEX, ref);
    lua_pushlstring(L_, arg.data(), arg.size());
    if (lua_pcall(L_, 1, 1, 0) != LUA_OK) {
        const char *msg = lua_tostring(L_, -1);
        if (editor_) editor_->SetStatusMessage(std::string("Lua error: ") + (msg ? msg : "?"));
        lua_pop(L_, 1);
        return false;
    }
    if (!lua_istable(L_, -1)) {
        lua_pop(L_, 1);
        return false;
    }
    lua_Integer n = static_cast<lua_Integer>(lua_rawlen(L_, -1));
    for (lua_Integer i = 1; i <= n; i++) {
        lua_rawgeti(L_, -1, i);
        if (lua_isstring(L_, -1)) out->emplace_back(lua_tostring(L_, -1));
        lua_pop(L_, 1);
    }
    lua_pop(L_, 1);
    return true;
}

bool LuaEnv::CallRefWithIntForString(int ref, long long arg, std::string *out) {
    if (ref == LUA_NOREF || ref == LUA_REFNIL || ref == 0) return false;
    lua_rawgeti(L_, LUA_REGISTRYINDEX, ref);
    lua_pushinteger(L_, arg);
    if (lua_pcall(L_, 1, 1, 0) != LUA_OK) {
        const char *msg = lua_tostring(L_, -1);
        if (editor_) editor_->SetStatusMessage(std::string("Lua error: ") + (msg ? msg : "?"));
        lua_pop(L_, 1);
        return false;
    }
    if (!lua_isstring(L_, -1)) {
        lua_pop(L_, 1);
        return false;
    }
    *out = lua_tostring(L_, -1);
    lua_pop(L_, 1);
    return true;
}

bool LuaEnv::CallRefWithStringForCompletionItems(int ref, const std::string &arg, std::vector<std::string> *texts,
                                                  std::vector<std::string> *kinds, std::vector<std::string> *details,
                                                  std::vector<std::string> *docs) {
    if (ref == LUA_NOREF || ref == LUA_REFNIL || ref == 0) return false;
    lua_rawgeti(L_, LUA_REGISTRYINDEX, ref);
    lua_pushlstring(L_, arg.data(), arg.size());
    if (lua_pcall(L_, 1, 1, 0) != LUA_OK) {
        const char *msg = lua_tostring(L_, -1);
        if (editor_) editor_->SetStatusMessage(std::string("Lua error: ") + (msg ? msg : "?"));
        lua_pop(L_, 1);
        return false;
    }
    if (!lua_istable(L_, -1)) {
        lua_pop(L_, 1);
        return false;
    }
    auto string_field = [this](const char *field) -> std::string {
        lua_getfield(L_, -1, field);
        std::string s = lua_isstring(L_, -1) ? lua_tostring(L_, -1) : "";
        lua_pop(L_, 1);
        return s;
    };
    lua_Integer n = static_cast<lua_Integer>(lua_rawlen(L_, -1));
    for (lua_Integer i = 1; i <= n; i++) {
        lua_rawgeti(L_, -1, i);
        if (lua_istable(L_, -1)) {
            texts->push_back(string_field("text"));
            kinds->push_back(string_field("kind"));
            details->push_back(string_field("detail"));
            docs->push_back(string_field("doc"));
        } else if (lua_isstring(L_, -1)) {
            texts->emplace_back(lua_tostring(L_, -1));
            kinds->emplace_back();
            details->emplace_back();
            docs->emplace_back();
        }
        lua_pop(L_, 1);
    }
    lua_pop(L_, 1);
    return true;
}

bool LuaEnv::CallRefWithStringForDetailDoc(int ref, const std::string &arg, std::string *detail, std::string *doc) {
    if (ref == LUA_NOREF || ref == LUA_REFNIL || ref == 0) return false;
    lua_rawgeti(L_, LUA_REGISTRYINDEX, ref);
    lua_pushlstring(L_, arg.data(), arg.size());
    if (lua_pcall(L_, 1, 1, 0) != LUA_OK) {
        const char *msg = lua_tostring(L_, -1);
        if (editor_) editor_->SetStatusMessage(std::string("Lua error: ") + (msg ? msg : "?"));
        lua_pop(L_, 1);
        return false;
    }
    if (!lua_istable(L_, -1)) {
        lua_pop(L_, 1);
        return false;
    }
    lua_getfield(L_, -1, "detail");
    *detail = lua_isstring(L_, -1) ? lua_tostring(L_, -1) : "";
    lua_pop(L_, 1);
    lua_getfield(L_, -1, "doc");
    *doc = lua_isstring(L_, -1) ? lua_tostring(L_, -1) : "";
    lua_pop(L_, 1);
    lua_pop(L_, 1);
    return true;
}

bool LuaEnv::CallRefWithBoolForBool(int ref, bool arg) {
    if (ref == LUA_NOREF || ref == LUA_REFNIL || ref == 0) return false;
    lua_rawgeti(L_, LUA_REGISTRYINDEX, ref);
    lua_pushboolean(L_, arg);
    if (lua_pcall(L_, 1, 1, 0) != LUA_OK) {
        const char *msg = lua_tostring(L_, -1);
        if (editor_) editor_->SetStatusMessage(std::string("Lua error: ") + (msg ? msg : "?"));
        lua_pop(L_, 1);
        return false;
    }
    bool result = lua_toboolean(L_, -1);
    lua_pop(L_, 1);
    return result;
}

bool LuaEnv::CallRefWithStringIntForBool(int ref, const std::string &arg, long long index) {
    if (ref == LUA_NOREF || ref == LUA_REFNIL || ref == 0) return false;
    lua_rawgeti(L_, LUA_REGISTRYINDEX, ref);
    lua_pushlstring(L_, arg.data(), arg.size());
    lua_pushinteger(L_, static_cast<lua_Integer>(index));
    if (lua_pcall(L_, 2, 1, 0) != LUA_OK) {
        const char *msg = lua_tostring(L_, -1);
        if (editor_) editor_->SetStatusMessage(std::string("Lua error: ") + (msg ? msg : "?"));
        lua_pop(L_, 1);
        return false;
    }
    bool result = lua_toboolean(L_, -1);
    lua_pop(L_, 1);
    return result;
}

bool LuaEnv::CallRefWithStringForBool(int ref, const std::string &arg) {
    if (ref == LUA_NOREF || ref == LUA_REFNIL || ref == 0) return false;
    lua_rawgeti(L_, LUA_REGISTRYINDEX, ref);
    lua_pushlstring(L_, arg.data(), arg.size());
    if (lua_pcall(L_, 1, 1, 0) != LUA_OK) {
        const char *msg = lua_tostring(L_, -1);
        if (editor_) editor_->SetStatusMessage(std::string("Lua error: ") + (msg ? msg : "?"));
        lua_pop(L_, 1);
        return false;
    }
    bool result = lua_toboolean(L_, -1);
    lua_pop(L_, 1);
    return result;
}

void LuaEnv::UnrefFunction(int ref) {
    if (ref != LUA_NOREF && ref != LUA_REFNIL) luaL_unref(L_, LUA_REGISTRYINDEX, ref);
}

bool LuaEnv::CallRefForWidgets(int ref, std::vector<std::pair<std::string, std::string>> *out) {
    if (ref == 0 || ref == LUA_NOREF || ref == LUA_REFNIL) return false;
    lua_rawgeti(L_, LUA_REGISTRYINDEX, ref);
    if (lua_pcall(L_, 0, 1, 0) != LUA_OK) {
        const char *msg = lua_tostring(L_, -1);
        if (editor_) editor_->SetStatusMessage(std::string("Lua error: ") + (msg ? msg : "?"));
        lua_pop(L_, 1);
        return false;
    }
    if (!lua_istable(L_, -1)) {
        lua_pop(L_, 1);
        return false;
    }
    lua_Integer n = static_cast<lua_Integer>(lua_rawlen(L_, -1));
    for (lua_Integer i = 1; i <= n; i++) {
        lua_rawgeti(L_, -1, i);
        if (lua_istable(L_, -1)) {
            lua_getfield(L_, -1, "text");
            std::string text = lua_isstring(L_, -1) ? lua_tostring(L_, -1) : "";
            lua_pop(L_, 1);
            lua_getfield(L_, -1, "hl");
            std::string hl = lua_isstring(L_, -1) ? lua_tostring(L_, -1) : "";
            lua_pop(L_, 1);
            out->emplace_back(text, hl);
        }
        lua_pop(L_, 1);
    }
    lua_pop(L_, 1);
    return true;
}

void LuaEnv::RegisterFrameHook(int ref) { frame_hook_refs_.push_back(ref); }

// A hook that returns `true` is a one-shot state machine announcing it's
// done (e.g. mep.activity_todo_start_agent's "wait for the workspace to
// switch, then wait for the terminal to come up" pair) -- without this,
// every such hook had no way to ever stop running and degenerated into a
// permanent no-op ("if done then return end") called every frame for the
// rest of the process, forever accumulating one more pointless Lua call
// per frame each time the action that registered it (e.g. starting an AI
// agent from the Todo panel) ran again. Existing hooks that return nothing
// (nil, the overwhelming majority -- the debounced buffer-changed/saved
// pollers this primitive was built for) are unaffected and stay
// registered exactly as before.
bool LuaEnv::CallFrameHookRef(int ref) {
    lua_rawgeti(L_, LUA_REGISTRYINDEX, ref);
    if (lua_pcall(L_, 0, 1, 0) != LUA_OK) {
        const char *msg = lua_tostring(L_, -1);
        if (editor_) editor_->SetStatusMessage(std::string("Lua error: ") + (msg ? msg : "?"));
        lua_pop(L_, 1);
        return false;
    }
    bool done = lua_toboolean(L_, -1);
    lua_pop(L_, 1);
    return done;
}

void LuaEnv::SetHookProfiling(bool on) {
    hook_profiling_ = on;
    hook_stats_.clear();
    hook_where_.clear();
}

// Where a frame hook was defined, as "chunk:line". A hook that only wraps
// another function (mep.on_buffer_changed's per-hook poller, say -- every
// one of them is the same closure) is reported as the function it wraps:
// its upvalue `fn`.
std::string LuaEnv::HookWhere(int ref) {
    auto cached = hook_where_.find(ref);
    if (cached != hook_where_.end()) return cached->second;
    lua_rawgeti(L_, LUA_REGISTRYINDEX, ref);
    for (int i = 1;; i++) {
        const char *name = lua_getupvalue(L_, -1, i);
        if (!name) break;
        if (std::strcmp(name, "fn") == 0 && lua_isfunction(L_, -1)) {
            lua_remove(L_, -2);  // keep the wrapped function in the hook's place
            break;
        }
        lua_pop(L_, 1);
    }
    lua_Debug ar{};
    lua_getinfo(L_, ">S", &ar);  // pops the function
    std::string src = ar.short_src;
    // A builtin chunk's name is its opening text; keep it short but telling.
    if (src.size() > 48) src = src.substr(0, 48) + "...";
    std::string where = src + ":" + std::to_string(ar.linedefined);
    hook_where_[ref] = where;
    return where;
}

void LuaEnv::RunFrameHooks() {
    // Index-based, bounded to this frame's starting count, and re-reading
    // frame_hook_refs_[i] fresh each iteration rather than caching an
    // iterator/pointer across the call: a hook can itself call
    // mep.on_frame (chaining a second wait-state, as the agent-start hooks
    // above do), which push_back's into this same vector and may
    // reallocate its buffer out from under a range-for/iterator -- this
    // loop only ever indexes into whatever buffer currently backs the
    // vector, so that reallocation is harmless. Newly-registered hooks are
    // left in place for next frame's pass rather than run immediately.
    size_t count = frame_hook_refs_.size();
    size_t write = 0;
    for (size_t i = 0; i < count; i++) {
        int ref = frame_hook_refs_[i];
        bool done;
        if (hook_profiling_) {
            const std::string where = HookWhere(ref);
            const auto t0 = std::chrono::steady_clock::now();
            done = CallFrameHookRef(ref);
            const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
            HookStat &s = hook_stats_[where];
            s.calls++;
            s.total_ms += ms;
            s.max_ms = std::max(s.max_ms, ms);
        } else {
            done = CallFrameHookRef(ref);
        }
        if (done) {
            hook_where_.erase(ref);  // (the ref number is reused for the next hook registered)
            luaL_unref(L_, LUA_REGISTRYINDEX, ref);
        } else {
            frame_hook_refs_[write++] = ref;
        }
    }
    for (size_t i = count; i < frame_hook_refs_.size(); i++) frame_hook_refs_[write++] = frame_hook_refs_[i];
    frame_hook_refs_.resize(write);
}

std::vector<std::string> LuaEnv::GetOrgTodoKeywords() const { return ReadOrgTodoKeywords(L_); }
