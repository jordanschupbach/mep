// Java language UI mode (<leader>uu / <leader>lu / :MepLanguageUi in a .java
// or .jsh buffer), kBuiltinLanguageUi's Java consumer, built on
// kBuiltinLanguageUiCommon (mep.language_ui_layout) in the Fortran and C#
// modes' shape. Included by main.cpp only; BuiltinLanguageUiJava() is the Lua
// chunk (help/java-mode.org is the user's page).
//
// The console is jshell's engine driven by the editor: console_source below
// is a small Java program over the jdk.jshell API -- the JShell state, its
// remote execution VM and SourceCodeAnalysis that the `jshell` tool itself is
// built on -- so inputs split into snippets as jshell splits them, values
// print as jshell prints them (`x ==> 5`), and jshell's /vars /methods
// /types /imports /list /drop /reset /open /env /history commands work. The
// launcher (in the Lua) compiles it once per JDK into ~/.cache/mep/java-ui/
// and runs it under rlwrap when there is one.
//
//   - Class path: the `CMD:` header's -cp/-classpath/--class-path, then
//     $MEP_JAVA_CLASSPATH, then $CLASSPATH. jshell takes it at startup, so
//     when the header's changes (checked on every send) the console restarts
//     its engine with the new one and replays the session (/env).
//   - Variables panel: /vars, /methods and /types as sections (with the
//     imports and the class path), rewritten after every input. Clicking a
//     row shows its Help.
//   - Help: /help NAME (gh) -- a session variable's type for `x.method`, the
//     session's own declarations, then Javadoc read by `mep-java-lsp --doc`
//     from the workspace, the file's package root, the source path
//     ($MEP_JAVA_SOURCEPATH, -sourcepath in the CMD: header) and class-path
//     directories (java_lsp_javadoc.h), else the JDK's own (src.zip, through
//     SourceCodeAnalysis.documentation).
//
// <leader>re sends the Visual selection (padded to its lines), else the line
// at the cursor, which the console extends while jshell finds it incomplete
// (a whole statement, method or class, with the file's imports brought
// along); messages point at the source file's lines. <leader>rr runs the
// CMD: header's command, else a file with a main method by single-file
// source launch (`java File.java`, with the class path), else /opens the
// file into the session.
#pragma once
#include <string>
#include "embed/language_ui/java.lua.h"

inline const char* BuiltinLanguageUiJava() {
    return kEmbed_language_ui_java_lua;
}
