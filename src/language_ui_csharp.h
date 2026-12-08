// C# language UI mode (<leader>uu in a .cs buffer), kBuiltinLanguageUi's
// C# consumer, built on kBuiltinLanguageUiCommon like the Crystal and Clojure
// modes. Included by main.cpp only; BuiltinLanguageUiCsharp() is the Lua
// chunk (help/csharp-mode.org is the user's page).
//
// The .NET SDK has no C# REPL and no Microsoft.CodeAnalysis.CSharp.Scripting,
// but it ships Roslyn, and Roslyn does interactive submissions natively: each
// console input is a script compilation chained to the previous one
// (CSharpCompilation.CreateScriptCompilation(..., previousScriptCompilation)),
// emitted to memory, loaded and run through its <Factory> entry point with
// the shared submission array -- what CSharp.Scripting does internally
// (ScriptBuilder.cs, ScriptExecutionState.cs). So variables, usings, methods
// and types persist, and nothing is re-run. kReplProgram is that console, a
// small .NET program the launcher (in kLua) builds once per SDK version into
// ~/.cache/mep/csharp-ui/<sdk version>/ against the SDK's own Roslyn
// ($(MSBuildBinPath)/Roslyn/bincore: no NuGet, works offline). After each
// input it writes the session's variables (Roslyn's declared types, values),
// definitions, kept inputs and history to files the panels poll, as in the
// other modes. gh / :help reads the reference pack's XML docs
// (packs/Microsoft.NETCore.App.Ref/<ver>/ref/net<N>.0/*.xml) through Roslyn's
// symbols, no network.
#pragma once

#include <string>
#include "embed/language_ui/csharp.lua.h"
#include "embed/language_ui/csharp_repl.cs.h"
#include "embed/language_ui/csharp_repl.csproj.h"

// The program is longer than the 64K a string literal is guaranteed.
namespace mep_csharp_ui {

inline const char *kReplProgram = kEmbed_language_ui_csharp_repl_cs;

inline const char *kReplProject = kEmbed_language_ui_csharp_repl_csproj;

inline const char *kLua = kEmbed_language_ui_csharp_lua;

}  // namespace mep_csharp_ui

// The mode's Lua chunk: the program and project as Lua strings, then the mode.
inline std::string BuiltinLanguageUiCsharp() {
    return std::string("local mep_csharp_ui_repl_source = [==[\n") + mep_csharp_ui::kReplProgram + "]==]\n" +
           "local mep_csharp_ui_project = [==[\n" + mep_csharp_ui::kReplProject + "]==]\n" + mep_csharp_ui::kLua;
}
