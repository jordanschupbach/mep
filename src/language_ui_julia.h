// Julia language UI mode (<leader>uu / <leader>lu / :MepLanguageUi in a .jl
// buffer), kBuiltinLanguageUi's Julia consumer, built on
// kBuiltinLanguageUiCommon (mep.language_ui_layout) like the Lua mode, whose
// shape it follows. Included by main.cpp only; BuiltinLanguageUiJulia() is
// the Lua chunk (help/julia-mode.org is the user's page).
//
// The console is the stock REPL -- `julia -i -L mep_init.jl`
// (mep.opt.julia_ui_cmd, default {'julia'}; a `# REPL:` comment replaces it
// via mep.language_ui_cmd) -- so line editing, history, help mode (`?`), pkg
// mode (`]`) and value display are Julia's own. It inherits mep's
// environment: JULIA_LOAD_PATH and JULIA_PROJECT from the dev shell, so
// `using Package` loads what it would in a terminal in that project (in
// datamunge, the Rosetta-generated Datamunge package).
//
// The init script (mep_julia_ui_init_template below) defines a module MepUI
// in Main and installs, through atreplinit, a prompt *function*: the REPL
// calls it before every prompt, so the panel files are rewritten after each
// evaluation -- the Lisp mode's prompt hook, with Julia's public API. As in
// the other modes, nothing reads the console's output; the panels are files
// the poll loop re-reads on a timer.
//   - Variables: the bindings the session has made in Main, with type and a
//     one-line value. Clicking a row inspects it.
//   - Modules: packages loaded since the console started, with their files.
//     Clicking one shows its docstring and exports in Help.
//   - Inspect: MepUI.view(x) -- the value displayed as at the REPL, plus
//     dump() of its structure.
//   - Help: MepUI.help("name") -- the docstring (what `?name` prints: for a
//     Rosetta-generated package, the C++ documentation) and the methods.
//
// Sending code. <leader>re and <leader>rr never paste into the prompt: they
// write the code to a file in the session directory, padded so its line
// numbers are the source's, and type one MepUI.eval_file(...) line, which
// runs it with include_string under the source file's name -- errors,
// @__FILE__ and @__DIR__ point at the real file. The block at the cursor is
// a top-level statement: from the nearest line at or above it that starts
// one at column 0 to just before the next (a whole function, struct, module
// or begin/let block, a docstring with what it documents).
#pragma once
#include "embed/language_ui/julia.lua.h"

inline const char* BuiltinLanguageUiJulia() {
    return kEmbed_language_ui_julia_lua;
}
