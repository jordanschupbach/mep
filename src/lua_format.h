#ifndef MEP_LUA_FORMAT_H
#define MEP_LUA_FORMAT_H

// mep's own Lua formatter: the builtin behind `gf` in a Lua buffer
// (mep.format_lua), and textDocument/formatting in mep-lua-lsp.
// A port of StyLua 2.3.1's layout rules (lua_format.c), checked byte for
// byte against `stylua -` with `just format-compare lua`.

#include <stdbool.h>

#include "base/str.h"

// StyLua 2.3.1's defaults: column_width 120, tabs (a tab counts as `indent`
// columns), indent_width 4, AutoPreferDouble quotes, call parentheses always,
// no simple-statement collapsing, Unix line endings.
typedef struct LuaFormatOptions {
    int width /* default: 120 */;
    int indent /* default: 4 */;
    bool use_tabs /* default: true */;
    // Re-lex the output and refuse (returning the input) if the program or its comments changed.
    bool verify /* default: true */;
} LuaFormatOptions;

/** @brief StyLua's defaults. */
#define LUA_FORMAT_OPTIONS_INIT {120, 4, true, true}

typedef struct LuaFormatResult {
    bool ok;
    Str text;        // the formatted text; on failure the input unchanged
    Str error;
    int error_line;  // 1-based; 0 when not tied to a line
} LuaFormatResult;

/** @brief Formats Lua source into *out (which it initializes); on failure `ok` is false and `text` is the input unchanged. */
void lua_format(StrView src, const LuaFormatOptions *opts, LuaFormatResult *out);
void lua_format_result_free(LuaFormatResult *r);

#endif  // MEP_LUA_FORMAT_H
