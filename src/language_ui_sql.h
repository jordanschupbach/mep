// SQL language UI mode (<leader>uu / <leader>lu / :MepLanguageUi in a .sql
// buffer), kBuiltinLanguageUi's SQL consumer, built on
// kBuiltinLanguageUiCommon (mep.language_ui_layout) like the Bash and Clojure
// modes. Included by main.cpp only; BuiltinLanguageUiSql() is the Lua chunk
// (help/sql-mode.org is the user's page). SQLite dialect.
//
// The console is the sqlite3 shell (under rlwrap when present). sqlite3 has
// no prompt hook, so -- unlike the other modes, whose consoles rewrite panel
// files after each prompt -- the panels read the session's database *file*
// with separate read-only `sqlite3 -readonly -json` jobs (mep.job_start),
// refreshed after each statement sent from mep and whenever the file (or its
// -wal / -journal) changes. That is why a file without a `-- database: PATH`
// line gets a scratch database file in the session directory rather than
// :memory:.
//
// Results never re-run a statement: a statement sent from the editor runs
// once, in the console, through a small `.read` script that captures its
// rows with `.mode json` + `.once FILE` (and its timing / rows changed from
// `.timer` / `.changes`, which land in the same file), each statement read
// from its own file named like the source and padded to its own line, so
// sqlite3's error messages point at the right place.
#pragma once
#include "embed/language_ui/sql.lua.h"

inline const char* BuiltinLanguageUiSql() {
    return kEmbed_language_ui_sql_lua;
}
