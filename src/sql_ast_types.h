#ifndef MEP_SQL_AST_TYPES_H
#define MEP_SQL_AST_TYPES_H

#include <stdbool.h>
#include <stddef.h>

#include "base/array.h"

// A statement range as sqlite3_complete() cuts the script.
typedef struct SqlChunk {
    int first_tok, end_tok;  // Half-open token range.
    int start, end;          // Half-open byte range.
} SqlChunk;
typedef ARRAY(SqlChunk) SqlChunks;

typedef struct SqlSyntaxLocation {
    int tok;     // Token near the error, or the EOF token for incomplete input.
    int offset;  // Byte offset, or -1 when SQLite reports no offset.
    bool syntax; // False for parser-action diagnostics.
    int chunk;   // Index into the script's statement ranges.
} SqlSyntaxLocation;

typedef struct SqlTokenPair {
    int first, second;  // Inclusive token range.
} SqlTokenPair;

typedef SqlTokenPair SqlTypeSpan;
typedef ARRAY(SqlTypeSpan) SqlTypeSpans;

typedef enum SqlExprKind {
    SQL_EXPR_LITERAL,  // op = the token
    SQL_EXPR_VARIABLE,  // op = the token
    SQL_EXPR_COLUMN,  // db.table.column, any prefix absent
    SQL_EXPR_FUNC,  // func(args) [FILTER (WHERE filter)] [OVER over | OVER over_name]
    SQL_EXPR_UNARY,  // op args[0]
    SQL_EXPR_BINARY,  // args[0] op args[1]
    SQL_EXPR_BETWEEN,  // args[0] [NOT] BETWEEN args[1] AND args[2]
    SQL_EXPR_LIKE,  // args[0] [NOT] LIKE args[1] [ESCAPE args[2]]
    SQL_EXPR_IN,  // args[0] [NOT] IN (args[1..]) | (select) | in_table
    SQL_EXPR_IS,  // args[0] IS [NOT] [DISTINCT FROM] args[1]
    SQL_EXPR_POSTFIX,  // args[0] ISNULL | NOTNULL | NOT NULL
    SQL_EXPR_COLLATE,  // args[0] COLLATE collation
    SQL_EXPR_CAST,  // CAST(args[0] AS type)
    SQL_EXPR_CASE,  // CASE [args[0] if has_operand] WHEN/THEN pairs [ELSE last]
    SQL_EXPR_EXISTS,  // EXISTS (select)
    SQL_EXPR_SUBQUERY,  // (select)
    SQL_EXPR_ROW,  // (args...)
    SQL_EXPR_PAREN,  // (args[0])
    SQL_EXPR_RAISE,  // RAISE(IGNORE | kind, args[0])
} SqlExprKind;

typedef enum SqlFromKind {
    SQL_FROM_KIND_TABLE,
    SQL_FROM_KIND_TABLE_FUNC,
    SQL_FROM_KIND_SUBQUERY,
    SQL_FROM_KIND_GROUP,
} SqlFromKind;

typedef enum SqlTableConstraintKind {
    SQL_TABLE_KIND_PRIMARY_KEY,
    SQL_TABLE_KIND_UNIQUE,
    SQL_TABLE_KIND_CHECK,
    SQL_TABLE_KIND_FOREIGN_KEY,
    SQL_TABLE_KIND_NAME,
} SqlTableConstraintKind;

typedef enum SqlStatementKind {
    SQL_STMT_EMPTY,
    SQL_STMT_SELECT,
    SQL_STMT_INSERT,
    SQL_STMT_UPDATE,
    SQL_STMT_DELETE,
    SQL_STMT_CREATE_TABLE,
    SQL_STMT_CREATE_VIEW,
    SQL_STMT_CREATE_INDEX,
    SQL_STMT_CREATE_TRIGGER,
    SQL_STMT_CREATE_VIRTUAL_TABLE,
    SQL_STMT_DROP_TABLE,
    SQL_STMT_DROP_VIEW,
    SQL_STMT_DROP_INDEX,
    SQL_STMT_DROP_TRIGGER,
    SQL_STMT_ALTER_TABLE,
    SQL_STMT_PRAGMA,
    SQL_STMT_BEGIN,
    SQL_STMT_COMMIT,
    SQL_STMT_ROLLBACK,
    SQL_STMT_SAVEPOINT,
    SQL_STMT_RELEASE,
    SQL_STMT_ATTACH,
    SQL_STMT_DETACH,
    SQL_STMT_VACUUM,
    SQL_STMT_REINDEX,
    SQL_STMT_ANALYZE,
} SqlStatementKind;

typedef enum SqlAlterKind {
    SQL_ALTER_KIND_ALTER_NONE,
    SQL_ALTER_KIND_RENAME_TABLE,
    SQL_ALTER_KIND_RENAME_COLUMN,
    SQL_ALTER_KIND_ADD_COLUMN,
    SQL_ALTER_KIND_DROP_COLUMN,
    SQL_ALTER_KIND_OTHER_ALTER,
} SqlAlterKind;

struct SqlName;
typedef ARRAY(struct SqlName) SqlNameListStorage;

struct SqlExpr;
typedef struct SqlExprListStorage {
    struct SqlExpr **items;
    size_t len, cap;
} SqlExprListStorage;

#endif
