// Rust language UI mode (<leader>uu / <leader>lu / :MepLanguageUi in a .rs
// buffer), kBuiltinLanguageUi's Rust consumer, built on
// kBuiltinLanguageUiCommon (mep.language_ui_layout) in the Visual Basic
// mode's shape. Included by main.cpp only; BuiltinLanguageUiRust() is the
// Lua chunk (help/rust-mode.org is the user's page).
//
// Rust has no REPL, so the console is cargo output plus docs: a Python
// program (console_source below, written into the session directory and
// started as `python3 mep_rust_console.py ...`; mep.opt.rust_ui_cmd replaces
// the python3) that runs, builds and tests the file and shows its /// docs:
//   - :run (<leader>rr, the Run button, <leader>re): the file's `CMD:`
//     header (main.cpp's mep_run_button_cmd_override; `// CMD: just
//     TARGET=lm_ex run-rust`) typed in mep's directory, else `cargo run`
//     in the nearest Cargo package (`--example NAME` for an example,
//     `--bin NAME` for src/bin/NAME.rs; `mep-rust-lsp --cargo-command`),
//     else rustc on the lone file. :build is `cargo build`, :test `cargo
//     test`. :MepRustRunOnSave (mep.opt.rust_ui_run_on_save) re-runs it on
//     every save of a .rs file of its package. Other typed lines run as
//     shell commands in the file's directory (cargo clippy, cargo doc).
//   - Help: :doc NAME (gh) -- `mep-rust-lsp --doc`, the /// docs of the
//     file, its Cargo workspace (members and path dependencies),
//     MEP_RUST_PATH and std, as Markdown; gh resolves the name on its line
//     (`df.select` is DataFrame::select when df is a DataFrame).
//   - Members: the file's items (`mep-rust-lsp --outline`), indented by
//     nesting; clicking one shows its doc.
//   - History: runs and commands; clicking one runs it again.
// Without the mode, the Run button still runs `cargo run` for a .rs file of
// a Cargo package (mep.rust_cargo_command below, from main.cpp's
// mep.run_button_run) unless Setup gave .rs a command of its own.
#pragma once
#include <string>
#include "embed/language_ui/rust.lua.h"

inline const char* BuiltinLanguageUiRust() {
    return kEmbed_language_ui_rust_lua;
}
