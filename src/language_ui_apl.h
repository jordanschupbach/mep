// APL language UI mode (<leader>uu / <leader>lu / :MepLanguageUi in an
// .apl/.apls/.aplf/.aplo/.apln/.aplc/.apli/.dyalog buffer), built on
// kBuiltinLanguageUiCommon (mep.language_ui_layout) like the other modes.
// Included by main.cpp only; BuiltinLanguageUiApl() is the Lua chunk
// (help/apl-mode.org is the user's page).
//
// The console is GNU APL's own interactive session -- `apl --silent
// --noCONT --noColor` (mep.opt.apl_ui_cmd; a `⍝ REPL:` comment replaces it
// via mep.language_ui_cmd, e.g. `⍝ REPL: dyalog`) -- below the source. When
// `apl` isn't on PATH but `dyalog` is, Dyalog is the console.
//
// Sending code never pastes a multi-line block into the prompt (GNU APL's
// ∇-editor and its one-line lambdas would see it line by line): <leader>rr
// writes the buffer (unsaved edits too) to run.apl in the session directory
// and types `)COPY run.apl` -- GNU APL runs a script file given to )COPY
// when it starts with `#!`, so the copy gets one, and loses any `)OFF`
// line. <leader>re sends the statement at the cursor: a one-line statement
// is typed as it is (its value prints as at the prompt); a tradfn (∇ ... ∇),
// a multi-line dfn or a control structure goes through eval.apl the same
// way. With Dyalog as the console, files are fixed with `2 ⎕FIX 'file://'`.
//
// The right column:
//   - Help (top): gh's documentation for the glyph, ⎕name, control word or
//     function under the cursor, from `mep-apl-lsp --doc` -- a glyph's
//     monadic and dyadic meanings, a user function's header and its ⍝ doc
//     lines (for a Rosetta-generated binding such as datamunge's, the C++
//     documentation), looked up in the buffer, the files under its
//     directory and MEP_APL_PATH.
//   - Glyphs (top, tabbed with Help): the language bar. Every primitive and
//     operator with its names and backtick key; clicking one inserts it at
//     the cursor in the source.
//   - Functions (bottom): the namespaces, functions, operators and
//     variables the file defines (`mep-apl-lsp --outline`), refreshed on
//     save; clicking one jumps to it.
#pragma once
#include "embed/language_ui/apl.lua.h"

inline const char* BuiltinLanguageUiApl() {
    return kEmbed_language_ui_apl_lua;
}
