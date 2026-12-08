// Tcl language UI mode (<leader>uu / <leader>lu / :MepLanguageUi in a .tcl
// buffer), kBuiltinLanguageUi's Tcl consumer, built on
// kBuiltinLanguageUiCommon (mep.language_ui_layout) in the Ruby mode's shape.
// Included by main.cpp only; BuiltinLanguageUiTcl() is the Lua chunk
// (help/tcl-mode.org is the user's page).
//
// The console is `tclsh mep_init.tcl` (mep.opt.tcl_ui_cmd, default
// {'tclsh'}; a `# REPL:` comment replaces it via mep.language_ui_cmd). tclsh
// only goes interactive without a script, so the init script ends in the
// same read-eval-print loop tclsh runs (prompt `% `, `> ` while a command is
// incomplete, results and error messages printed, the event loop serviced
// while it waits, tcl_interactive set). It inherits mep's environment:
// TCLLIBPATH (tclsh's own auto_path), and MEP_TCL_PATH and the source file's
// directory, which the init script appends to auto_path, so
// `package require datamunge` loads what it would in that project.
//
// The panels are files the poll loop re-reads; the loop rewrites them before
// each prompt (only when they change):
//   - Variables: `info vars` of the global namespace (what tclsh starts with
//     left out): scalars with their value, arrays with their size. Clicking
//     a row inspects it.
//   - Procs: `info procs` -- the global ones and those of the namespaces the
//     session created, with their arguments. Clicking one shows its Help.
//   - Packages: the packages loaded (`package present`), and auto_path.
//   - Inspect: ::mep::view name -- the value, as a list and a dict when it
//     is one, or an array's elements.
//   - Help: ::mep::help name -- for a proc, its arguments with defaults and
//     the comment block above its definition, read by `mep-tcl-lsp --doc`
//     from the files the session sourced (`source` is wrapped to record
//     them, `package require` included) and auto_path; for a built-in, the
//     usage line and manual text from the server's vocabulary.
//
// Sending code. <leader>re and <leader>rr never paste into the prompt: they
// write the code to a file in the session directory, padded so its line
// numbers are the source's, and type one ::mep::eval_file line, which evaluates
// it at the global level with [info script] naming the source file (so
// `file dirname [info script]` finds its siblings); error traces count the
// source's lines. The block at the cursor is a top-level command: from the
// nearest line at or above it that starts one to where it is complete (a
// whole proc, namespace eval or if {...}).
#pragma once
#include "embed/language_ui/tcl.lua.h"

inline const char* BuiltinLanguageUiTcl() {
    return kEmbed_language_ui_tcl_lua;
}
