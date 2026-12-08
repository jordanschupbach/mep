// Go language UI mode (<leader>uu / <leader>lu / :MepLanguageUi in a .go
// buffer), kBuiltinLanguageUi's Go consumer, built on
// kBuiltinLanguageUiCommon (mep.language_ui_layout) in the Fortran mode's
// shape. Included by main.cpp only; BuiltinLanguageUiGo() is the Lua chunk
// (help/go-mode.org is the user's page).
//
// Go has no REPL, so the console is run output plus docs: a Python program
// (console_source below, written into the session directory and started as
// `python3 mep_go_console.py ...`; mep.opt.go_ui_cmd or a `// REPL:` comment
// replaces the python3) that runs the file and shows godoc:
//   - :run (<leader>rr, the Run button, <leader>re): the file's `CMD:`
//     header (main.cpp's mep_run_button_cmd_override) typed in mep's
//     directory, else `go run .` in the file's directory for a package main
//     of several files, `go run FILE` for one, `go build .` for a library.
//     :MepGoRunOnSave (mep.opt.go_ui_run_on_save) re-runs it whenever a .go
//     file of the package is saved. Other typed lines run as shell commands
//     in the package's directory (go test ./..., go vet).
//   - Help: :doc NAME (gh) -- `mep-go-lsp --doc`, which reads doc comments
//     of the package, its imports by name (alias or package clause), the
//     main module, replace directives to local directories, vendor/, the
//     module cache and GOROOT (go_lsp_pkgdoc.h); `go doc NAME` when the
//     server finds nothing.
//   - Exports: the package's exported identifiers (`mep-go-lsp --exports`;
//     every top-level name for a package main) and its imports; clicking a
//     name shows its doc, clicking an import lists that package's exports.
//   - History: runs and commands; clicking one runs it again.
#pragma once
#include <string>
#include "embed/language_ui/go.lua.h"

inline const char* BuiltinLanguageUiGo() {
    return kEmbed_language_ui_go_lua;
}
