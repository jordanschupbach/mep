// Lua language UI mode (<leader>uu / <leader>lu / :MepLanguageUi in a .lua
// buffer), kBuiltinLanguageUi's Lua consumer, built on
// kBuiltinLanguageUiCommon (mep.language_ui_layout) like the Bash and SQL
// modes. Included by main.cpp only; BuiltinLanguageUiLua() is the Lua chunk
// (help/lua-mode.org is the user's page).
//
// The console is the stock interactive interpreter -- `lua -i mep_init.lua`
// (mep.opt.lua_ui_cmd, default {'lua'}; a `-- REPL:` comment replaces it via
// mep.language_ui_cmd) -- so it keeps lua.c's own readline line editing,
// history and expression printing. It is spawned like every other console
// (mep.terminal_here_argv -> execvp), inheriting mep's whole environment:
// PATH, LUA_PATH/LUA_CPATH and LUA_INIT from the dev shell or direnv, so
// `require` resolves exactly as it would in a shell in that project.
//
// The init script (mep_lua_ui_init_template below) defines mep_eval,
// mep_run, mep_help and mep_view, and hooks the prompt: lua.c (5.4) prints
// _PROMPT through luaL_tolstring, so a table whose __tostring rewrites the
// panel files runs before every prompt -- the Bash mode's PROMPT_COMMAND,
// with no REPL of our own. (5.1-5.3 and LuaJIT read _PROMPT with
// lua_tostring, which ignores __tostring: there the panels refresh after
// each mep_* call only.) As in the other modes, nothing reads the console's
// output; the panels are files the poll loop re-reads on a timer.
//
// Sending code. Pasting lines into the stock REPL (mod1+Enter) runs them one
// line at a time -- an incomplete chunk continues at `>>` -- and every line
// is its own chunk, so a `local` from one line is gone on the next. So
// <leader>re and <leader>rr never paste code: they write it to a file in the
// session directory and type one `mep_eval(path, chunkname)` /
// `mep_run(...)` line, which loads the whole text as a single chunk named
// after the source file (padded so line numbers match it -- errors and
// debug.getinfo point at the real file and line). Top-level `local`
// declarations (at column 0, outside long strings) are rewritten to global
// assignments first (mep.opt.lua_ui_globalize_locals, on by default), so
// what a block or file defines stays reachable from the console and shows
// up in the Globals panel -- the R/Python "source into the session"
// behavior. The rewrite is line-preserving and leaves indented locals (in
// functions, do-blocks) alone.
#pragma once
#include "embed/language_ui/lua.lua.h"

inline const char* BuiltinLanguageUiLua() {
    return kEmbed_language_ui_lua_lua;
}
