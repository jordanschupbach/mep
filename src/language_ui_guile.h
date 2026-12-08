// Guile Scheme language UI mode (<leader>uu / <leader>lu / :MepLanguageUi in
// a .scm buffer), kBuiltinLanguageUi's Guile consumer, built on
// kBuiltinLanguageUiCommon (mep.language_ui_layout) in the Ruby mode's shape.
// Included by main.cpp only; BuiltinLanguageUiGuile() is the Lua chunk
// (help/guile-mode.org is the user's page).
//
// The console is the stock Guile REPL -- `guile -q -l mep_init.scm`
// (mep.opt.guile_ui_cmd, default {'guile'}; a `;; REPL:` comment replaces it
// via mep.language_ui_cmd). -q leaves ~/.guile out (so no colorized
// printer); the init script turns on (ice-9 readline) when it is installed,
// for line editing and history. It inherits mep's environment:
// GUILE_LOAD_PATH (Guile's own), and MEP_GUILE_PATH and the source file's
// directory, which the init script adds to %load-path, so
// `(use-modules (datamunge))` loads what it would in that project.
//
// The init script defines mep-* procedures in (guile-user) and adds a
// before-read-hook, so the panel files are rewritten (only when they change)
// before each prompt; the poll loop re-reads them on a timer.
//   - Module: (module-map ...) of the REPL's current module -- the bindings
//     the session made, with a procedure's arguments or a value. Clicking a
//     row inspects it.
//   - Modules: the current module, the modules it uses, and the
//     directories added to %load-path.
//   - Inspect: (mep-view 'name) -- the value pretty-printed, its type, a
//     procedure's arguments and documentation.
//   - Help: (mep-help 'name) -- what the session knows (the procedure's
//     arguments, the module it comes from, (procedure-documentation) and
//     `,describe`'s object-documentation, which also covers Guile's own
//     reference), then the docstring `mep-scheme-lsp --doc` reads from the
//     defining module's source on %load-path (for a Rosetta-generated
//     module, the C++ documentation in its procedures' docstrings).
//
// Sending code. <leader>re and <leader>rr never paste into the prompt: they
// write the code to a file in the session directory, padded so its line
// numbers are the source's, and type one (mep-eval-file ...) line, which
// reads it as if from the source file and compiles it form by form in the
// current module -- definitions stay, and errors name the source's lines.
// The REPL prints the last value. The block at the cursor is the top-level
// form around it.
#pragma once
#include "embed/language_ui/guile.lua.h"

inline const char* BuiltinLanguageUiGuile() {
    return kEmbed_language_ui_guile_lua;
}
