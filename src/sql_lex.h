#ifndef MEP_SQL_LEX_H
#define MEP_SQL_LEX_H

#include "base/array.h"
#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef uint8_t SqlTokenKind;
enum {
    SQL_TOK_EOF,
    SQL_TOK_SPACE,
    SQL_TOK_COMMENT,
    SQL_TOK_ILLEGAL,
    // punctuation / operators
    SQL_TOK_SEMI, SQL_TOK_LP, SQL_TOK_RP, SQL_TOK_COMMA, SQL_TOK_DOT, SQL_TOK_PLUS, SQL_TOK_MINUS,
    SQL_TOK_STAR, SQL_TOK_SLASH, SQL_TOK_REM, SQL_TOK_CONCAT, SQL_TOK_PTR,
    SQL_TOK_EQ, SQL_TOK_NE, SQL_TOK_LT, SQL_TOK_LE, SQL_TOK_GT, SQL_TOK_GE, SQL_TOK_BIT_AND, SQL_TOK_BIT_OR,
    SQL_TOK_BIT_NOT, SQL_TOK_LSHIFT, SQL_TOK_RSHIFT,
    // literals and names
    SQL_TOK_ID, SQL_TOK_STRING, SQL_TOK_INTEGER, SQL_TOK_FLOAT, SQL_TOK_QNUMBER, SQL_TOK_BLOB,
    SQL_TOK_VARIABLE,
    // keywords (TK_ names; several spellings share one: JOIN_KW, LIKE_KW, CTIME_KW, TEMP)
    SQL_TOK_ABORT, SQL_TOK_ACTION, SQL_TOK_ADD, SQL_TOK_AFTER, SQL_TOK_ALL, SQL_TOK_ALTER, SQL_TOK_ALWAYS,
    SQL_TOK_ANALYZE, SQL_TOK_AND, SQL_TOK_AS, SQL_TOK_ASC, SQL_TOK_ATTACH, SQL_TOK_AUTOINCR,
    SQL_TOK_BEFORE, SQL_TOK_BEGIN, SQL_TOK_BETWEEN, SQL_TOK_BY, SQL_TOK_CASCADE, SQL_TOK_CASE, SQL_TOK_CAST,
    SQL_TOK_CHECK, SQL_TOK_COLLATE, SQL_TOK_COLUMN_KW, SQL_TOK_COMMIT,
    SQL_TOK_CONFLICT, SQL_TOK_CONSTRAINT, SQL_TOK_CREATE, SQL_TOK_CTIME_KW, SQL_TOK_CURRENT, SQL_TOK_DATABASE,
    SQL_TOK_DEFAULT, SQL_TOK_DEFERRABLE, SQL_TOK_DEFERRED,
    SQL_TOK_DELETE, SQL_TOK_DESC, SQL_TOK_DETACH, SQL_TOK_DISTINCT, SQL_TOK_DO, SQL_TOK_DROP, SQL_TOK_EACH,
    SQL_TOK_ELSE, SQL_TOK_END, SQL_TOK_ESCAPE, SQL_TOK_EXCEPT, SQL_TOK_EXCLUDE,
    SQL_TOK_EXCLUSIVE, SQL_TOK_EXISTS, SQL_TOK_EXPLAIN, SQL_TOK_FAIL, SQL_TOK_FILTER, SQL_TOK_FIRST,
    SQL_TOK_FOLLOWING, SQL_TOK_FOR, SQL_TOK_FOREIGN, SQL_TOK_FROM,
    SQL_TOK_GENERATED, SQL_TOK_GROUP, SQL_TOK_GROUPS, SQL_TOK_HAVING, SQL_TOK_IF, SQL_TOK_IGNORE,
    SQL_TOK_IMMEDIATE, SQL_TOK_IN, SQL_TOK_INDEX, SQL_TOK_INDEXED,
    SQL_TOK_INITIALLY, SQL_TOK_INSERT, SQL_TOK_INSTEAD, SQL_TOK_INTERSECT, SQL_TOK_INTO, SQL_TOK_IS,
    SQL_TOK_IS_NULL, SQL_TOK_JOIN, SQL_TOK_JOIN_KW, SQL_TOK_KEY, SQL_TOK_LAST, SQL_TOK_LIKE_KW,
    SQL_TOK_LIMIT, SQL_TOK_MATCH, SQL_TOK_MATERIALIZED, SQL_TOK_NO, SQL_TOK_NOT, SQL_TOK_NOTHING,
    SQL_TOK_NOT_NULL, SQL_TOK_NULL, SQL_TOK_NULLS, SQL_TOK_OF, SQL_TOK_OFFSET, SQL_TOK_ON, SQL_TOK_OR,
    SQL_TOK_ORDER, SQL_TOK_OTHERS, SQL_TOK_OVER, SQL_TOK_PARTITION, SQL_TOK_PLAN, SQL_TOK_PRAGMA,
    SQL_TOK_PRECEDING, SQL_TOK_PRIMARY, SQL_TOK_QUERY, SQL_TOK_RAISE, SQL_TOK_RANGE,
    SQL_TOK_RECURSIVE, SQL_TOK_REFERENCES, SQL_TOK_REINDEX, SQL_TOK_RELEASE, SQL_TOK_RENAME, SQL_TOK_REPLACE,
    SQL_TOK_RESTRICT, SQL_TOK_RETURNING, SQL_TOK_ROLLBACK,
    SQL_TOK_ROW, SQL_TOK_ROWS, SQL_TOK_SAVEPOINT, SQL_TOK_SELECT, SQL_TOK_SET, SQL_TOK_TABLE, SQL_TOK_TEMP,
    SQL_TOK_THEN, SQL_TOK_TIES, SQL_TOK_TO, SQL_TOK_TRANSACTION, SQL_TOK_TRIGGER,
    SQL_TOK_UNBOUNDED, SQL_TOK_UNION, SQL_TOK_UNIQUE, SQL_TOK_UPDATE, SQL_TOK_USING, SQL_TOK_VACUUM,
    SQL_TOK_VALUES, SQL_TOK_VIEW, SQL_TOK_VIRTUAL, SQL_TOK_WHEN, SQL_TOK_WHERE,
    SQL_TOK_WINDOW, SQL_TOK_WITH, SQL_TOK_WITHOUT,
};

#ifdef __cplusplus
enum class SqlTok : uint8_t {
    Eof = SQL_TOK_EOF,
    Space = SQL_TOK_SPACE,
    Comment = SQL_TOK_COMMENT,
    Illegal = SQL_TOK_ILLEGAL,
    Semi = SQL_TOK_SEMI,
    LP = SQL_TOK_LP,
    RP = SQL_TOK_RP,
    Comma = SQL_TOK_COMMA,
    Dot = SQL_TOK_DOT,
    Plus = SQL_TOK_PLUS,
    Minus = SQL_TOK_MINUS,
    Star = SQL_TOK_STAR,
    Slash = SQL_TOK_SLASH,
    Rem = SQL_TOK_REM,
    Concat = SQL_TOK_CONCAT,
    Ptr = SQL_TOK_PTR,
    Eq = SQL_TOK_EQ,
    Ne = SQL_TOK_NE,
    Lt = SQL_TOK_LT,
    Le = SQL_TOK_LE,
    Gt = SQL_TOK_GT,
    Ge = SQL_TOK_GE,
    BitAnd = SQL_TOK_BIT_AND,
    BitOr = SQL_TOK_BIT_OR,
    BitNot = SQL_TOK_BIT_NOT,
    LShift = SQL_TOK_LSHIFT,
    RShift = SQL_TOK_RSHIFT,
    Id = SQL_TOK_ID,
    String = SQL_TOK_STRING,
    Integer = SQL_TOK_INTEGER,
    Float = SQL_TOK_FLOAT,
    QNumber = SQL_TOK_QNUMBER,
    Blob = SQL_TOK_BLOB,
    Variable = SQL_TOK_VARIABLE,
    Abort = SQL_TOK_ABORT,
    Action = SQL_TOK_ACTION,
    Add = SQL_TOK_ADD,
    After = SQL_TOK_AFTER,
    All = SQL_TOK_ALL,
    Alter = SQL_TOK_ALTER,
    Always = SQL_TOK_ALWAYS,
    Analyze = SQL_TOK_ANALYZE,
    And = SQL_TOK_AND,
    As = SQL_TOK_AS,
    Asc = SQL_TOK_ASC,
    Attach = SQL_TOK_ATTACH,
    Autoincr = SQL_TOK_AUTOINCR,
    Before = SQL_TOK_BEFORE,
    Begin = SQL_TOK_BEGIN,
    Between = SQL_TOK_BETWEEN,
    By = SQL_TOK_BY,
    Cascade = SQL_TOK_CASCADE,
    Case = SQL_TOK_CASE,
    Cast = SQL_TOK_CAST,
    Check = SQL_TOK_CHECK,
    Collate = SQL_TOK_COLLATE,
    ColumnKw = SQL_TOK_COLUMN_KW,
    Commit = SQL_TOK_COMMIT,
    Conflict = SQL_TOK_CONFLICT,
    Constraint = SQL_TOK_CONSTRAINT,
    Create = SQL_TOK_CREATE,
    CtimeKw = SQL_TOK_CTIME_KW,
    Current = SQL_TOK_CURRENT,
    Database = SQL_TOK_DATABASE,
    Default = SQL_TOK_DEFAULT,
    Deferrable = SQL_TOK_DEFERRABLE,
    Deferred = SQL_TOK_DEFERRED,
    Delete = SQL_TOK_DELETE,
    Desc = SQL_TOK_DESC,
    Detach = SQL_TOK_DETACH,
    Distinct = SQL_TOK_DISTINCT,
    Do = SQL_TOK_DO,
    Drop = SQL_TOK_DROP,
    Each = SQL_TOK_EACH,
    Else = SQL_TOK_ELSE,
    End = SQL_TOK_END,
    Escape = SQL_TOK_ESCAPE,
    Except = SQL_TOK_EXCEPT,
    Exclude = SQL_TOK_EXCLUDE,
    Exclusive = SQL_TOK_EXCLUSIVE,
    Exists = SQL_TOK_EXISTS,
    Explain = SQL_TOK_EXPLAIN,
    Fail = SQL_TOK_FAIL,
    Filter = SQL_TOK_FILTER,
    First = SQL_TOK_FIRST,
    Following = SQL_TOK_FOLLOWING,
    For = SQL_TOK_FOR,
    Foreign = SQL_TOK_FOREIGN,
    From = SQL_TOK_FROM,
    Generated = SQL_TOK_GENERATED,
    Group = SQL_TOK_GROUP,
    Groups = SQL_TOK_GROUPS,
    Having = SQL_TOK_HAVING,
    If = SQL_TOK_IF,
    Ignore = SQL_TOK_IGNORE,
    Immediate = SQL_TOK_IMMEDIATE,
    In = SQL_TOK_IN,
    Index = SQL_TOK_INDEX,
    Indexed = SQL_TOK_INDEXED,
    Initially = SQL_TOK_INITIALLY,
    Insert = SQL_TOK_INSERT,
    Instead = SQL_TOK_INSTEAD,
    Intersect = SQL_TOK_INTERSECT,
    Into = SQL_TOK_INTO,
    Is = SQL_TOK_IS,
    IsNull = SQL_TOK_IS_NULL,
    Join = SQL_TOK_JOIN,
    JoinKw = SQL_TOK_JOIN_KW,
    Key = SQL_TOK_KEY,
    Last = SQL_TOK_LAST,
    LikeKw = SQL_TOK_LIKE_KW,
    Limit = SQL_TOK_LIMIT,
    Match = SQL_TOK_MATCH,
    Materialized = SQL_TOK_MATERIALIZED,
    No = SQL_TOK_NO,
    Not = SQL_TOK_NOT,
    Nothing = SQL_TOK_NOTHING,
    NotNull = SQL_TOK_NOT_NULL,
    Null = SQL_TOK_NULL,
    Nulls = SQL_TOK_NULLS,
    Of = SQL_TOK_OF,
    Offset = SQL_TOK_OFFSET,
    On = SQL_TOK_ON,
    Or = SQL_TOK_OR,
    Order = SQL_TOK_ORDER,
    Others = SQL_TOK_OTHERS,
    Over = SQL_TOK_OVER,
    Partition = SQL_TOK_PARTITION,
    Plan = SQL_TOK_PLAN,
    Pragma = SQL_TOK_PRAGMA,
    Preceding = SQL_TOK_PRECEDING,
    Primary = SQL_TOK_PRIMARY,
    Query = SQL_TOK_QUERY,
    Raise = SQL_TOK_RAISE,
    Range = SQL_TOK_RANGE,
    Recursive = SQL_TOK_RECURSIVE,
    References = SQL_TOK_REFERENCES,
    Reindex = SQL_TOK_REINDEX,
    Release = SQL_TOK_RELEASE,
    Rename = SQL_TOK_RENAME,
    Replace = SQL_TOK_REPLACE,
    Restrict = SQL_TOK_RESTRICT,
    Returning = SQL_TOK_RETURNING,
    Rollback = SQL_TOK_ROLLBACK,
    Row = SQL_TOK_ROW,
    Rows = SQL_TOK_ROWS,
    Savepoint = SQL_TOK_SAVEPOINT,
    Select = SQL_TOK_SELECT,
    Set = SQL_TOK_SET,
    Table = SQL_TOK_TABLE,
    Temp = SQL_TOK_TEMP,
    Then = SQL_TOK_THEN,
    Ties = SQL_TOK_TIES,
    To = SQL_TOK_TO,
    Transaction = SQL_TOK_TRANSACTION,
    Trigger = SQL_TOK_TRIGGER,
    Unbounded = SQL_TOK_UNBOUNDED,
    Union = SQL_TOK_UNION,
    Unique = SQL_TOK_UNIQUE,
    Update = SQL_TOK_UPDATE,
    Using = SQL_TOK_USING,
    Vacuum = SQL_TOK_VACUUM,
    Values = SQL_TOK_VALUES,
    View = SQL_TOK_VIEW,
    Virtual = SQL_TOK_VIRTUAL,
    When = SQL_TOK_WHEN,
    Where = SQL_TOK_WHERE,
    Window = SQL_TOK_WINDOW,
    With = SQL_TOK_WITH,
    Without = SQL_TOK_WITHOUT,
};
#endif

typedef struct SqlLexToken {
#ifdef __cplusplus
    SqlTok type = SqlTok::Eof;
    int start = 0, len = 0;
#else
    SqlTokenKind type;
    int start, len;
#endif
} SqlLexToken;
typedef ARRAY(SqlLexToken) SqlLexTokens;

typedef struct SqlLexer {
    StrView text;
    size_t pos;
    SqlTokenKind last;
    bool ended;
} SqlLexer;

bool sql_is_fallback(SqlTokenKind type);
SqlTokenKind sql_keyword_type(StrView word);
const char *sql_keyword_at(size_t index);
bool sql_lex_next(SqlLexer *lexer, SqlLexToken *token);
void sql_dequote(Str *out, StrView raw);
void sql_upper(Str *out, StrView text);
typedef ARRAY(int) SqlLineStarts;

typedef struct SqlByteRange {
#ifdef __cplusplus
    int line = 0, col = 0, end_line = 0, end_col = 0;
#else
    int line, col, end_line, end_col;
#endif
} SqlByteRange;

void sql_build_line_index(StrView text, SqlLineStarts *starts);
void sql_copy_line_index(SqlLineStarts *out, const SqlLineStarts *starts);
void sql_byte_range(const SqlLineStarts *starts, int first, int end, SqlByteRange *out);
int sql_line_for_offset(const int *starts, size_t count, int offset);
int sql_line_start(const int *starts, size_t count, int size, int line);
int sql_line_offset(const int *starts, size_t count, int size, int line, int col);

#ifdef __cplusplus
}
#endif

#endif
