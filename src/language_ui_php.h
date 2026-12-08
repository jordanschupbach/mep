// PHP language UI mode (<leader>uu / <leader>lu / :MepLanguageUi in a .php
// buffer), kBuiltinLanguageUi's PHP consumer, built on
// kBuiltinLanguageUiCommon (mep.language_ui_layout) in language_ui_vb.h's
// shape. Included by main.cpp only; BuiltinLanguageUiPhp() is the Lua chunk
// (help/php-mode.org is the user's page).
//
// The console is run output plus docs: a Python program (console_source
// below, written into the session directory and started as
// `python3 mep_php_console.py ...`; mep.opt.php_ui_cmd replaces the python3)
// that runs the file and shows its PHPDoc:
//   - :run (<leader>rr, the Run button, <leader>re): the file's `CMD:`
//     header (main.cpp's mep_run_button_cmd_override; datamunge's examples
//     carry `// CMD: just TARGET=x run-php`) typed in mep's directory, else
//     `php FILE` (mep.opt.php_ui_php) in the file's directory.
//     :MepPhpRunOnSave (mep.opt.php_ui_run_on_save) re-runs it on every save
//     of a .php file in its directory. Other typed lines run as shell
//     commands in the file's directory (composer test, php -a).
//   - Help: :doc NAME (gh) -- `mep-php-lsp --doc`, which renders the PHPDoc
//     (/** ... */ with @param/@return/...) of the file, the workspace's .php
//     files and MEP_PHP_PATH as Markdown.
//   - Members: the file's declarations (`mep-php-lsp --outline`), indented
//     by nesting; clicking one shows its doc.
//   - History: runs and commands; clicking one runs it again.
#pragma once
#include <string>
#include "embed/language_ui/php.lua.h"

inline const char* BuiltinLanguageUiPhp() {
    return kEmbed_language_ui_php_lua;
}
