// Ruby language UI mode (<leader>uu / <leader>lu / :MepLanguageUi in a .rb
// buffer), kBuiltinLanguageUi's Ruby consumer, built on
// kBuiltinLanguageUiCommon (mep.language_ui_layout) like the Julia mode,
// whose shape it follows. Included by main.cpp only; BuiltinLanguageUiRuby()
// is the Lua chunk (help/ruby-mode.org is the user's page).
//
// The console is the stock irb -- `irb -r mep_init.rb` (mep.opt.ruby_ui_cmd,
// default {'irb'}; a `# REPL:` comment replaces it via mep.language_ui_cmd)
// -- so line editing, history, completion and value display are irb's own.
// It inherits mep's environment: RUBYLIB, GEM_HOME/GEM_PATH and BUNDLE_GEMFILE
// from the dev shell, so `require 'datamunge'` loads what it would in a
// terminal in that project.
//
// The init script (mep_ruby_ui_init_template below) defines a module MepUI
// and prepends a hook to IRB::Context#evaluate, so the panel files are
// rewritten after each evaluation (a one-second timer thread stands in when
// there is no irb). As in the other modes, nothing reads the console's
// output; the panels are files the poll loop re-reads on a timer.
//   - Variables: the session's local variables, instance variables of
//     main, constants and top-level methods it defined, with class and a
//     one-line value. Clicking a row inspects it.
//   - Features: files `require`d since the console started ($LOADED_FEATURES)
//     and the $LOAD_PATH. Clicking one opens it.
//   - Inspect: MepUI.view(x) -- the value pretty-printed, its class,
//     ancestors, instance variables and own methods.
//   - Help: MepUI.help("name") -- the YARD documentation, read from the
//     source by `mep-ruby-lsp --doc` (for a Rosetta-generated gem, the C++
//     documentation in its .rb stubs), after resolving the name in the live
//     session: `frame.filter` finds frame's class and the method's owner,
//     and the files that define it go along with the session's $LOAD_PATH.
//     The runtime's own view (parameters, owner, source location,
//     ancestors) follows.
//
// Sending code. <leader>re and <leader>rr never paste into the prompt: they
// write the code to a file in the session directory, padded so its line
// numbers are the source's, and type one MepUI.eval_file(...) line, which
// evaluates it in irb's binding under the source file's name -- locals it
// assigns stay in the session, and errors, __FILE__, __dir__ and
// require_relative point at the real file. The value is irb's to display.
// The block at the cursor is a top-level statement: from the nearest line at
// or above it that starts one at column 0 to just before the next (a whole
// class, module, def or do...end call).
#pragma once
#include "embed/language_ui/ruby.lua.h"

inline const char* BuiltinLanguageUiRuby() {
    return kEmbed_language_ui_ruby_lua;
}
