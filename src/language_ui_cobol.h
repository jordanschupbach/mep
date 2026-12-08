// COBOL language UI mode (<leader>uu / <leader>lu / :MepLanguageUi in a
// .cob/.cbl/.cobol/.cpy buffer), built on kBuiltinLanguageUiCommon
// (mep.language_ui_layout) like the C/C++ mode it is modelled on. Included
// by main.cpp only; BuiltinLanguageUiCobol() is the Lua chunk.
//
// COBOL has no REPL, so the console is a plain shell below the source
// (where the compiled program runs), and the right column holds:
//   - Build: what cobc said. `cobc -fsyntax-only` runs when the mode opens
//     and after every save (and on <leader>re), so syntax errors and
//     missing copybooks show up without a full build; <leader>rr's build
//     shows its command and messages here too. `file:line: kind: message`
//     rows are clickable.
//   - Help: gh's view of the name under the cursor -- the language
//     server's hover (mep-cobol-lsp: a copybook record's or field's `*>>`
//     doc block, the C++ documentation rosetta writes into the bindings it
//     generates) kept in a tab instead of a popup.
//   - Copybooks (bottom): each `COPY` the file makes, resolved the way
//     mep-cobol-lsp resolves it (the file's directory, $COBCPY, then `-I`
//     in the Run button's Setup flags), with the 01 records it declares
//     and the CALLs each one documents; clicking a record opens the
//     copybook there. A copybook is re-read only when its mtime changes.
// <leader>rr (run_source): writes the buffer, builds it with the Run
// button's own per-project compiler and flags (mep.run_button_config_for:
// `cobc -x` unless Setup says otherwise -- add `-I DIR -L DIR -lfoo` there
// for bindings) into the session directory, and on success runs the
// executable in the shell below.
#pragma once
#include "embed/language_ui/cobol.lua.h"

inline const char* BuiltinLanguageUiCobol() {
    return kEmbed_language_ui_cobol_lua;
}
