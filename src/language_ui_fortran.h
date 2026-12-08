// Fortran language UI mode (<leader>uu / <leader>lu / :MepLanguageUi in a
// .f90/.f95/.f03/.f08/.f/.for buffer), kBuiltinLanguageUi's Fortran consumer,
// built on kBuiltinLanguageUiCommon (mep.language_ui_layout) in the Julia
// mode's shape. Included by main.cpp only; BuiltinLanguageUiFortran() is the
// Lua chunk (help/fortran-mode.org is the user's page).
//
// Fortran has no REPL gfortran can drive (LFortran is not packaged), so the
// console is mep's own emulation, the way the C++ mode's crepl is one: a
// Python program (console_source below, written into the session directory
// and started as `python3 mep_fortran_console.py ...`; mep.opt.fortran_ui_cmd
// or a `! REPL:` comment replaces the python3). The session is the `use`
// statements, declarations, derived types, procedures and modules entered so
// far plus every executable input that ran; each input regenerates one
// program from them (procedures after `contains`, modules ahead of it),
// compiles it with the Run button's compiler and Setup flags (plus $FFLAGS
// and mep.opt.fortran_ui_flags) and runs it from the start, showing only what
// was printed after a marker written just before the new statements. An input
// that fails to compile or exits non-zero is dropped; messages point at the
// source file's lines (or `inputN:` for typed ones). A lone expression is
// printed. Modules a `use` names are compiled from source when a .f90 on the
// search path ($MEP_FORTRAN_PATH, -I in the flags, the file's directory, mep's
// working directory) defines them and no -I directory has a prebuilt .mod.
//
// The panels are files the console writes and the poll loop re-reads:
//   - Variables: every declared variable with its type and current value,
//     from print statements the console generates after the last input
//     (an array's shape and first elements; a derived type's components when
//     list-directed output can print them). Clicking a row shows its Help.
//   - Session: the use statements, modules, types, interfaces, procedures.
//   - History: the inputs the session kept; clicking one re-runs it.
//   - Help: `:help NAME` / gh -- a session definition, or one found in the
//     used modules' sources (following their own uses) with the FORD doc
//     comments around it (`!>` above, `!!` below or trailing), a procedure's
//     arguments, a type's components, a module's contents; else gfortran's
//     intrinsics from mep's Fortran vocabulary (`mep-fortran-lsp --intrinsic`).
//
// <leader>re sends the piece at the cursor (the console picks it from a
// snapshot of the buffer: a whole module/procedure/type/interface with its
// docs, or inside a program the statement or construct there, bringing the
// program's use statements along); a Visual selection is sent as is.
// <leader>rr builds and runs a program file -- or runs its `CMD:` line, the
// Run button's own header (main.cpp's mep_run_button_cmd_override) -- and
// loads a file of modules into the session.
#pragma once
#include <string>
#include "embed/language_ui/fortran.lua.h"

inline const char* BuiltinLanguageUiFortran() {
    return kEmbed_language_ui_fortran_lua;
}
