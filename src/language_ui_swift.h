// Swift language UI mode (<leader>uu / <leader>lu / :MepLanguageUi in a .swift
// buffer), kBuiltinLanguageUi's Swift consumer, built on
// kBuiltinLanguageUiCommon (mep.language_ui_layout) in language_ui_vb.h's
// shape. Included by main.cpp only; BuiltinLanguageUiSwift() is the Lua chunk
// (help/swift-mode.org is the user's page).
//
// The console is run output plus docs: a Python program (console_source
// below, written into the session directory and started as
// `python3 mep_swift_console.py ...`; mep.opt.swift_ui_cmd replaces the python3)
// that runs the file and shows its DocC doc:
//   - :run (<leader>rr, the Run button, <leader>re): the file's `CMD:`
//     header (main.cpp's mep_run_button_cmd_override; datamunge's examples
//     carry `// CMD: just TARGET=x run-swift`) typed in mep's directory, else
//     `swift FILE` (mep.opt.swift_ui_swift) in the file's directory.
//     :MepSwiftRunOnSave (mep.opt.swift_ui_run_on_save) re-runs it on every save
//     of a .swift file in its directory. Other typed lines run as shell
//     commands in the file's directory (swift build, swift test).
//   - :build: `swift build` in the file's package (the nearest
//     Package.swift), else the lone file compiled with swiftc into the
//     session directory.
//   - Help: :doc NAME (gh) -- `mep-swift-lsp --doc`, which renders the DocC doc
//     (`///` and `/** */` comments) of the file, the workspace's .swift
//     files and MEP_SWIFT_PATH as Markdown.
//   - Members: the file's declarations (`mep-swift-lsp --outline`), indented
//     by nesting; clicking one shows its doc.
//   - History: runs and commands; clicking one runs it again.
#pragma once
#include <string>
#include "embed/language_ui/swift.lua.h"

inline const char* BuiltinLanguageUiSwift() {
    return kEmbed_language_ui_swift_lua;
}
