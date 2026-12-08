// Visual Basic (VB.NET) language UI mode (<leader>uu / <leader>lu /
// :MepLanguageUi in a .vb buffer), kBuiltinLanguageUi's VB consumer, built on
// kBuiltinLanguageUiCommon (mep.language_ui_layout) in the Go mode's shape.
// Included by main.cpp only; BuiltinLanguageUiVb() is the Lua chunk
// (help/vb-mode.org is the user's page).
//
// VB has no REPL, so the console is run output plus docs: a Python program
// (console_source below, written into the session directory and started as
// `python3 mep_vb_console.py ...`; mep.opt.vb_ui_cmd replaces the python3)
// that runs the file and shows its XML doc comments:
//   - :run (<leader>rr, the Run button, <leader>re): the file's `CMD:`
//     header (main.cpp's mep_run_button_cmd_override; `' CMD: just
//     TARGET=x run-vb`) typed in mep's directory, else `dotnet run
//     --project P` where P is the nearest .vbproj above the file or one
//     generated for just that file (`mep-vb-lsp --run-project FILE`).
//     :MepVbRunOnSave (mep.opt.vb_ui_run_on_save) re-runs it on every save
//     of a .vb file in its directory. Other typed lines run as shell
//     commands in the file's directory (dotnet build, dotnet test).
//   - Help: :doc NAME (gh) -- `mep-vb-lsp --doc`, which renders the
//     ''' <summary>/<param>/<returns>/... comments of the file, the
//     workspace's .vb files and MEP_VB_PATH as Markdown.
//   - Members: the file's declarations (`mep-vb-lsp --outline`), indented
//     by nesting; clicking one shows its doc.
//   - History: runs and commands; clicking one runs it again.
#pragma once
#include <string>
#include "embed/language_ui/vb.lua.h"

inline const char* BuiltinLanguageUiVb() {
    return kEmbed_language_ui_vb_lua;
}
