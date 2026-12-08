// Octave language UI mode (<leader>uu / <leader>lu / :MepLanguageUi in a .m
// buffer), kBuiltinLanguageUi's Octave consumer, built on
// kBuiltinLanguageUiCommon (mep.language_ui_layout) in the Ruby mode's shape.
// Included by main.cpp only; BuiltinLanguageUiOctave() is the Lua chunk
// (help/octave-mode.org is the user's page).
//
// The console is the stock `octave-cli -q --persist --eval "source('mep_init.m')"`
// (mep.opt.octave_ui_cmd, default {'octave-cli'}; a `% REPL:` comment replaces
// it via mep.language_ui_cmd), so line editing, history, completion and value
// display are Octave's own. It inherits mep's environment (OCTAVE_PATH,
// MEP_OCTAVE_PATH). The init script adds to the load path: the source file's
// directory, $MEP_OCTAVE_PATH, and the --path/-p directories of an `octave`
// command in the file's `CMD:` line (the Run button's own header).
//
// The init script defines mep_* command-line functions and registers an
// input-event hook (add_input_event_hook: it runs while the prompt waits), so
// the panel files are rewritten (at most twice a second, only when they
// change) after each command. Nothing reads the console's output; the
// panels are files the poll loop re-reads on a timer.
//   - Workspace: `whos` of the base workspace -- name, class, size and a
//     one-line value. Clicking a row inspects it.
//   - Path: the directories added to the load path since the console
//     started, and the loaded packages.
//   - Inspect: mep_view(x) -- disp of the value, class, size, a struct's
//     fields, an object's methods.
//   - Help: mep_help('name') -- Octave's own `help name` (a .m file's comment
//     block, a built-in's docstring), with `which`; when Octave has no text
//     (a .oct function without a docstring, a command-line function in a
//     sourced script), `mep-octave-lsp --doc` reads the comment blocks of
//     the .m files on the session's path and of the scripts it ran -- for a
//     Rosetta-generated .oct library, the .m stubs carrying its help text.
//
// Sending code. <leader>re and <leader>rr never paste into the prompt: they
// write the code to a file in the session directory, named after the source
// and padded so its line numbers are the source's, and type one `source`
// line (<leader>rr: mep_run, which also cds to the file's directory and
// adds it to the path, like Octave's `run`), in the base workspace --
// variables it assigns stay in the session, and errors name the source's
// lines. The block at the cursor is a top-level statement: a whole function,
// if/for/while/switch/try ... end, or a single (continued) line.
#pragma once
#include "embed/language_ui/octave.lua.h"

inline const char* BuiltinLanguageUiOctave() {
    return kEmbed_language_ui_octave_lua;
}
