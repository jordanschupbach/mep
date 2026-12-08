// OCaml language UI mode (<leader>uu / <leader>lu / :MepLanguageUi in a .ml
// buffer), kBuiltinLanguageUi's OCaml consumer, built on
// kBuiltinLanguageUiCommon (mep.language_ui_layout) like the Ruby and Julia
// modes, whose shape it follows. Included by main.cpp only;
// BuiltinLanguageUiOcaml() is the Lua chunk (help/ocaml-mode.org is the
// user's page).
//
// The console is utop when it is on PATH, else the stock `ocaml` toplevel
// (mep.opt.ocaml_ui_cmd overrides; a `(* REPL: ... *)` comment replaces it
// via mep.language_ui_cmd), started with `-init mep_init.ml`, so line
// editing, history, completion and the display of values are its own. It
// inherits mep's environment (OCAMLPATH, OPAM_SWITCH_PREFIX, ...), so
// `#require "pkg"` / `#load` find what they would in a terminal.
//
// The init script (mep_ocaml_ui_init_template below) defines a module MepUI
// whose help and view work in any toplevel, then `#use`s mep_env.ml, which
// loads the compiler libraries (`#directory "+compiler-libs"`, ocamlcommon)
// to read the toplevel's environment: the panel files are rewritten before
// each phrase is read (a wrapper around Toploop.parse_toplevel_phrase, and
// UTop.at_new_command under utop). Without the compiler libraries the
// panels stay empty and the rest still works. As in the other modes,
// nothing reads the console's output; the panels are files the poll loop
// re-reads on a timer.
//   - Variables: the values the session defined, with type and a short
//     value, and its types. Clicking a value inspects it.
//   - Modules: the modules the session defined (clicking one shows its
//     help), then the toplevel's load path (#directory, #require).
//   - Inspect: MepUI.view "x" -- the type and the whole value, or a
//     module's signature.
//   - Help: MepUI.help "List.map" -- the odoc documentation from the .mli,
//     read by `mep-ocaml-lsp --doc` as the source file sees it (its opens,
//     with the toplevel's load path), then the session's own view: the
//     value's type or the module's signature.
//
// Sending code. <leader>re and <leader>rr never paste into the prompt: they
// write the code to a file in the session directory, after a line-number
// directive (`# 12 "/path/src.ml"`), and type one `#use "...";;` line, so the
// toplevel's messages name the source file and line. The phrase at the
// cursor is a top-level item: from the nearest line at or above it that
// starts one at column 0 to just before the next.
#pragma once
#include "embed/language_ui/ocaml.lua.h"

inline const char* BuiltinLanguageUiOcaml() {
    return kEmbed_language_ui_ocaml_lua;
}
