#ifndef MEP_SQL_PARSE_H
#define MEP_SQL_PARSE_H

// SQLite's SQL, read the way SQLite reads it: the tokenizer is a port of
// src/tokenize.c (character classes, keyword table, the context-sensitive
// WINDOW/OVER/FILTER words, digit separators) and the parser
// (sql_parse.c) is a hand-written recursive-descent reading of
// src/parse.y -- the same productions, the same %fallback list (a keyword
// such as KEY, ROWS or REPLACE is an identifier wherever an identifier can
// be shifted and the keyword itself cannot), and the same three syntax
// error messages on the same token:
//
//   near "X": syntax error      the first token no statement can continue with
//   incomplete input            the input ended inside a statement
//   unrecognized token: "X"     a token the tokenizer cannot read
//
// Like the sqlite3 shell, a script is cut into statements the way
// sqlite3_complete() cuts it (src/complete.c: a `;` ends a statement except
// inside CREATE TRIGGER ... END), each statement is parsed on its own, and
// one syntax error is reported per statement; the next statement starts
// fresh. tools/sql_parse_check.py measures all of this against SQLite
// itself (sqlite3_prepare_v2 + sqlite3_error_offset).
//
// No libsqlite, no tree-sitter, nothing spawned: pure functions over text.
// Positions are byte offsets into the text; SqlLineStarts maps them to the
// 0-based line / byte column the LSP speaks.

#include "base/mem.h"
#include "sql_ast_types.h"
#include "sql_lex.h"
typedef SqlNameListStorage SqlNames;
typedef SqlExprListStorage SqlExprList;
typedef ARRAY(SqlExprList) SqlExprListList;
typedef ARRAY(SqlTokenPair) SqlTokenPairList;
typedef struct SqlName SqlName;
typedef ARRAY(SqlName) SqlNameList;
typedef struct SqlOrderTerm SqlOrderTerm;
typedef ARRAY(SqlOrderTerm) SqlOrderTermList;
typedef struct SqlWindowSpec SqlWindowSpec;
typedef struct SqlWindowDef SqlWindowDef;
typedef ARRAY(SqlWindowDef) SqlWindowDefList;
typedef struct SqlExpr SqlExpr;
typedef struct SqlCte SqlCte;
typedef ARRAY(SqlCte) SqlCteList;
typedef struct SqlWith SqlWith;
typedef struct SqlResultCol SqlResultCol;
typedef ARRAY(SqlResultCol) SqlResultColList;
typedef struct SqlFromItem SqlFromItem;
typedef ARRAY(SqlFromItem) SqlFromItemList;
typedef struct SqlCore SqlCore;
typedef ARRAY(SqlCore) SqlCoreList;
typedef struct SqlSelect SqlSelect;
typedef struct SqlColumnDef SqlColumnDef;
typedef ARRAY(SqlColumnDef) SqlColumnDefList;
typedef struct SqlTableConstraint SqlTableConstraint;
typedef ARRAY(SqlTableConstraint) SqlTableConstraintList;
typedef struct SqlSetItem SqlSetItem;
typedef ARRAY(SqlSetItem) SqlSetItemList;
typedef struct SqlUpsert SqlUpsert;
typedef ARRAY(SqlUpsert) SqlUpsertList;
typedef struct SqlStmt SqlStmt;
typedef ARRAY(SqlStmt) SqlStmtList;
typedef struct SqlSyntaxError SqlSyntaxError;
typedef ARRAY(SqlSyntaxError) SqlSyntaxErrorList;
struct SqlName {

    int tok;
    StrView text; // dequoted
};
struct SqlOrderTerm {
    SqlExpr *expr;
};
struct SqlWindowSpec {

    int first, last;
    SqlName base; // `OVER (w ORDER BY ...)`: the window it extends
    SqlExprList partition;
    SqlOrderTermList order;
    SqlExprList frame; // the frame bounds' expressions
};
struct SqlWindowDef {
    SqlName name;
    SqlWindowSpec spec;
};
struct SqlExpr {

    SqlExprKind kind;
    int first, last, op;
    bool negated, star, distinct, has_operand, has_else;
    SqlName db, table, column;
    SqlName func;
    SqlExprList args;
    SqlSelect *select;
    SqlName in_db, in_table;
    SqlOrderTermList order; // aggregate ORDER BY
    SqlExpr *filter;
    SqlWindowSpec *over;
    SqlName over_name;
    SqlName collation;
    StrView type; // CAST's type, words joined by one space
};
struct SqlCte {

    int first, last;
    SqlName name;
    SqlNames columns;
    SqlSelect *select;
};
struct SqlWith {

    int first, last;
    bool recursive;
    SqlCteList ctes;
};
struct SqlResultCol {

    int first, last;
    bool star;
    SqlExpr *expr; // null for * and t.*
    SqlName alias;
    SqlName star_table; // t.*
};
struct SqlFromItem {

    SqlFromKind kind;
    int first, last;
    int join_first, join_last;
    bool comma_join, natural, left_or_right;
    SqlName db, name, alias;
    SqlExprList args; // table-valued function arguments
    SqlSelect *select;
    SqlFromItemList group; // `(a JOIN b)`
    SqlExpr *on;
    SqlNames using_cols;
    SqlName indexed; // INDEXED BY name
};
struct SqlCore {

    int first, last, compound_op;
    bool is_values, distinct, has_from;
    SqlExprListList rows; // VALUES
    SqlResultColList cols;
    SqlFromItemList from;
    SqlExpr *where;
    SqlExprList group;
    SqlExpr *having;
    SqlWindowDefList windows;
    SqlOrderTermList order;
    SqlExpr *limit, *offset;
};
struct SqlSelect {

    int first, last;
    SqlWith *with;
    SqlCoreList cores;
};
struct SqlColumnDef {

    int first, last, type_first, type_last;
    bool primary_key, not_null, unique, autoincrement, generated;
    SqlName name;
    StrView type;      // declared type words joined by one space ("" when absent)
    SqlExprList exprs; // DEFAULT (...), CHECK (...), AS (...)
    SqlName ref_table;
    SqlNames ref_cols;
    SqlName collation;
};
struct SqlTableConstraint {

    SqlTableConstraintKind kind;
    int first, last;
    SqlName name;
    SqlOrderTermList terms; // PRIMARY KEY / UNIQUE columns
    SqlExpr *check;
    SqlNames cols; // FOREIGN KEY (cols)
    SqlName ref_table;
    SqlNames ref_cols;
};
struct SqlSetItem {
    SqlNames cols;
    SqlExpr *value;
};
struct SqlUpsert {

    int first, last;
    bool do_update;
    SqlOrderTermList target;
    SqlExpr *target_where;
    SqlSetItemList set;
    SqlExpr *where;
};
struct SqlStmt {

    SqlStatementKind kind;
    SqlAlterKind alter;
    int first, last; // Inclusive tokens, including a trailing semicolon.
    int explain;     // 1 for EXPLAIN, 2 for EXPLAIN QUERY PLAN.
    int insert_or;
    int trigger_time, trigger_event, begin_tok;
    int value_first, value_last;
    bool broken, temp, if_not_exists, if_exists, unique;
    bool without_rowid, strict, replace, default_values;
    SqlWith *with;
    SqlSelect *select;       // SELECT; INSERT ... SELECT; CREATE VIEW/TABLE ... AS; a trigger's SELECT
    SqlName db, name, alias; // the table/view/index/trigger the statement is about
    SqlNames columns;        // INSERT (cols) / CREATE VIEW v(cols) / UPDATE OF cols
    SqlColumnDefList coldefs;
    SqlTableConstraintList constraints;
    SqlSetItemList set;
    SqlFromItemList from;
    SqlExpr *where;
    SqlResultColList returning;
    SqlUpsertList upserts;
    SqlOrderTermList order;
    SqlExpr *limit, *offset;
    SqlName on_db, on_table;
    SqlOrderTermList index_terms;
    SqlStmtList body;
    SqlExpr *when;
    SqlName module;
    SqlTokenPairList module_args; // token ranges, inclusive
    SqlName column, new_name;
    SqlColumnDef *add_column;
    SqlExprList exprs;
};
struct SqlSyntaxError {

    int tok;         // Token near the error, or the EOF token for incomplete input.
    int offset;      // Byte offset, or -1 when SQLite reports no offset.
    bool syntax;     // False for parser-action diagnostics.
    int chunk;       // Index into the script's statement ranges.
    StrView message; // SQLite's wording
};
// Source, names, all AST nodes and their lists live until sql_parse_free.
typedef struct {
    Arena arena;
    StrView text;
    SqlLexTokens tokens;
    SqlChunks chunks;
    SqlStmtList stmts;
    SqlSyntaxErrorList errors;
    SqlTypeSpans type_spans;
} SqlParse;
StrView sql_token_text(const SqlParse *p, int tok);
SqlParse sql_parse_script(StrView text);
void sql_parse_free(SqlParse *p);
bool sql_settled(StrView text);
Str sql_blank_commands(StrView text);
#endif
