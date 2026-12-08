// JavaScript (Node.js) language UI mode (<leader>uu / <leader>lu /
// :MepLanguageUi in a .js / .mjs / .cjs buffer), built on
// kBuiltinLanguageUiCommon (mep.language_ui_layout) like the Julia and Lua
// modes, whose shape it follows. Included by main.cpp only;
// BuiltinLanguageUiJavascript() is the Lua chunk (help/javascript-mode.org
// is the user's page).
//
// The console is the stock `node` REPL -- `node mep_init.js`
// (mep.opt.javascript_ui_cmd, default {'node'}; a `// REPL:` comment
// replaces it via mep.language_ui_cmd) -- started by an init script that
// calls repl.start() with the stock evaluator, so line editing, completion,
// `.editor`, top-level await and value display are Node's own. It inherits
// mep's environment: NODE_PATH from the dev shell, so `require('pkg')`
// loads what it would in a terminal in that project (in datamunge,
// `@datamunge/datamungejs`, the Rosetta-generated addon).
//
// The init script (mep_javascript_ui_init_template below) wraps the REPL's
// eval: every input -- typed or sent -- is rewritten (top-level
// `const`/`let`/`class` become globals that can be re-declared, static
// `import` becomes `await import()`, `export` is dropped), evaluated by the
// stock evaluator, and then the panel files are rewritten. Lines starting
// with `:` are the mode's own commands (:help, :inspect, :eval, :run).
// Nothing reads the console's output; the panels are files the poll loop
// re-reads on a timer.
//   - Variables: the globals the session has made, with kind and value.
//     Clicking a row inspects it.
//   - Modules: what the session require()d or import()ed, with version and
//     file. Clicking one shows its documentation in Help.
//   - History: what was evaluated, newest last; sent code with its lines.
//   - Inspect: `:inspect x` -- util.inspect of the value, a few levels deep.
//   - Help: `:help name` -- the JSDoc a package's TypeScript declarations
//     (`types` / `typings` in its package.json, or the .d.ts beside its
//     main) give the name, read by `mep-js-lsp --dts-doc` (the language
//     server's own .d.ts reader) or, when that binary predates the flag, a
//     small reader in the init script; then the runtime: a function's
//     signature from its source and arity, a class's methods, an object's
//     keys, a Node built-in module's exports.
//
// Sending code. <leader>re and <leader>rr never paste into the prompt: they
// write the code to a file in the session directory, padded so its line
// numbers are the source's, and type one `:eval "file" "source"` line,
// which evaluates it under the source file's name with `require`,
// `__filename` and `__dirname` relative to that file -- stack traces point
// at the real file and line. The block at the cursor is a top-level
// statement: from the nearest line at or above it that starts one at
// column 0, outside any bracket, to just before the next (a whole function
// or class, an object literal, a chained call).
#pragma once
#include "embed/language_ui/javascript.lua.h"

inline const char* BuiltinLanguageUiJavascript() {
    return kEmbed_language_ui_javascript_lua;
}
