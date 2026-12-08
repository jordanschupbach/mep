// Perl language UI mode (<leader>uu / <leader>lu / :MepLanguageUi in a .pl,
// .pm or .t buffer), kBuiltinLanguageUi's Perl consumer, built on
// kBuiltinLanguageUiCommon (mep.language_ui_layout) in language_ui_php.h's
// shape. Included by main.cpp only; BuiltinLanguageUiPerl() is the Lua chunk
// (help/perl-mode.org is the user's page).
//
// The console is run output plus docs: a Python program (console_source
// below, written into the session directory and started as
// `python3 mep_perl_console.py ...`; mep.opt.perl_ui_cmd replaces the python3)
// that runs the file and shows its POD:
//   - :run (<leader>rr, the Run button, <leader>re): the file's `CMD:`
//     header (main.cpp's mep_run_button_cmd_override; datamunge's examples
//     carry `# CMD: just TARGET=x run-perl`) typed in mep's directory, else
//     `perl FILE` (mep.opt.perl_ui_perl) in the file's directory.
//     :MepPerlRunOnSave (mep.opt.perl_ui_run_on_save) re-runs it on every save
//     of a Perl file in its directory. Other typed lines run as shell
//     commands in the file's directory (prove -l t, perl -de0).
//   - Help: :doc NAME (gh) -- `mep-perl-lsp --doc`, which renders the POD
//     of the file, the workspace's Perl files and MEP_PERL_PATH as Markdown;
//     a name none of them declares goes to `perldoc` (a builtin, a module).
//   - Members: the file's declarations (`mep-perl-lsp --outline`), indented
//     by nesting; clicking one shows its doc.
//   - History: runs and commands; clicking one runs it again.
//
// .pl is also Prolog's extension: mep.language_ui_extensions.pl is a function
// that answers 'perl' only when mep.buffer_pl_dialect does (main.cpp), so a
// Prolog mode can claim the rest.
#pragma once
#include <string>
#include "embed/language_ui/perl.lua.h"

inline const char* BuiltinLanguageUiPerl() {
    return kEmbed_language_ui_perl_lua;
}
