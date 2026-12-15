#ifndef MEP_SQL_AST_H
#define MEP_SQL_AST_H

// SQLite's SQL, read the way SQLite reads it: the tokenizer is a port of
// src/tokenize.c (character classes, keyword table, the context-sensitive
// WINDOW/OVER/FILTER words, digit separators) and the parser
// (sql_parse.cpp) is a hand-written recursive-descent reading of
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
// Positions are byte offsets into the text; SqlLineIndex maps them to the
// 0-based line / byte column the LSP speaks.

#include <cstdint>
#include <cstdlib>
#include <memory>
#include <type_traits>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "base/cxx_fields.h"
#include "sql_ast_types.h"
#include "sql_lex.h"

// --- Tokens -------------------------------------------------------------

using SqlToken = SqlLexToken;

/** @brief Whether a token type is one of SQLite's keywords (anything from Abort on). */
inline bool SqlIsKeyword(SqlTok t) { return t >= SqlTok::Abort; }

/** @brief Whether a keyword falls back to an identifier (parse.y's %fallback ID list). */
bool SqlIsFallback(SqlTok t);

/** @brief The keyword a word spells (case-insensitively), or SqlTok::Id. */
SqlTok SqlKeywordType(std::string_view word);

/** @brief Every keyword spelling SQLite knows, upper case, sorted. */
const std::vector<std::string> &SqlKeywordList();

/**
 * @brief SQLite's tokenizer over a whole text: every non-whitespace token, including comments, ending with an Eof
 *        token at text.size(). WINDOW, OVER and FILTER are already resolved (they are identifiers unless followed
 *        by what makes them keywords, exactly as tokenize.c decides).
 */
std::vector<SqlToken> SqlTokenize(std::string_view text);

/** @brief An identifier's or string's value: quotes removed, doubled quotes collapsed. */
std::string SqlDequote(std::string_view raw);

/** @brief Maps byte offsets to 0-based (line, byte column) pairs. */
class SqlLineIndex {
public:
    explicit SqlLineIndex(std::string_view text);
    ~SqlLineIndex() { std::free(starts_.items); }
    SqlLineIndex(const SqlLineIndex &other);
    SqlLineIndex &operator=(const SqlLineIndex &other);
    SqlLineIndex(SqlLineIndex &&other) noexcept;
    SqlLineIndex &operator=(SqlLineIndex &&other) noexcept;
    SqlByteRange Range(int first, int end) const;
    int Line(int offset) const;
    int Col(int offset) const;
    int Offset(int line, int col) const;
    int LineCount() const { return static_cast<int>(starts_.len); }
    int LineStart(int line) const;

private:
    SqlLineStarts starts_{};
    int size_ = 0;
};

// --- AST ----------------------------------------------------------------
//
// Token references are indices into SqlParse::tokens (which holds every
// token, comments included); -1 means absent.

// Individually owned parse nodes use the same allocator as their C payloads.
struct SqlAstAllocation {
    static void *operator new(size_t size) { return xmalloc(size); }
    static void operator delete(void *memory) noexcept { std::free(memory); }
};

// Owns a C string buffer while preserving the C++ AST's value semantics.
class SqlAstString : public mep_cxx::StrField {
public:
    using mep_cxx::StrField::operator=;

    SqlAstString() : StrField{} {}
    ~SqlAstString() { str_free(c()); }
    SqlAstString(const SqlAstString &other) : SqlAstString() {
        StrField::operator=(other);
    }
    SqlAstString &operator=(const SqlAstString &other) {
        StrField::operator=(other);
        return *this;
    }
    SqlAstString(SqlAstString &&other) noexcept : SqlAstString() { swap(other); }
    SqlAstString &operator=(SqlAstString &&other) noexcept {
        if (this != &other) {
            str_free(c());
            swap(other);
        }
        return *this;
    }

private:
    void swap(SqlAstString &other) noexcept {
        std::swap(ptr, other.ptr);
        std::swap(len, other.len);
        std::swap(cap, other.cap);
    }
};

struct SqlName : SqlNameFields {
    SqlName() : SqlNameFields SQL_NAME_FIELDS_INIT {}
    SqlAstString text;  // dequoted
    bool ok() const { return tok >= 0; }
};

// C-allocated contiguous storage for AST records with C++ object lifetimes.
template <typename T>
class SqlAstList {
public:
    SqlAstList() = default;
    ~SqlAstList() {
        std::destroy_n(items_, len_);
        std::free(items_);
    }
    SqlAstList(const SqlAstList &other) : SqlAstList() {
        reserve(other.len_);
        for (const T &value : other) push_back(T(value));
    }
    SqlAstList &operator=(const SqlAstList &other) {
        if (this != &other) {
            SqlAstList copy(other);
            swap(copy);
        }
        return *this;
    }
    SqlAstList(SqlAstList &&other) noexcept { swap(other); }
    SqlAstList &operator=(SqlAstList &&other) noexcept {
        if (this != &other) {
            SqlAstList old(std::move(*this));
            swap(other);
        }
        return *this;
    }

    size_t size() const { return len_; }
    bool empty() const { return len_ == 0; }
    T *begin() { return items_; }
    T *end() { return len_ ? items_ + len_ : items_; }
    const T *begin() const { return items_; }
    const T *end() const { return len_ ? items_ + len_ : items_; }
    T &operator[](size_t i) { return items_[i]; }
    const T &operator[](size_t i) const { return items_[i]; }
    const T &front() const { return items_[0]; }
    const T &back() const { return items_[len_ - 1]; }
    void push_back(T value) {
        reserve(len_ + 1);
        std::construct_at(items_ + len_, std::move(value));
        ++len_;
    }

private:
    void reserve(size_t count) {
        static_assert(std::is_nothrow_move_constructible_v<T>);
        if (count <= cap_) return;
        size_t capacity = cap_;
        auto *next = static_cast<T *>(array_grow_(nullptr, &capacity, count, sizeof(T)));
        if (len_) {
            std::uninitialized_move_n(items_, len_, next);
            std::destroy_n(items_, len_);
        }
        std::free(items_);
        items_ = next;
        cap_ = capacity;
    }

    void swap(SqlAstList &other) noexcept {
        std::swap(items_, other.items_);
        std::swap(len_, other.len_);
        std::swap(cap_, other.cap_);
    }

    T *items_ = nullptr;
    size_t len_ = 0, cap_ = 0;
};

using SqlNames = SqlAstList<SqlName>;
static_assert(sizeof(SqlNames) == sizeof(SqlNameListStorage));
static_assert(alignof(SqlNames) == alignof(SqlNameListStorage));

struct SqlExpr;
struct SqlSelect;
using SqlExprP = std::unique_ptr<SqlExpr>;
using SqlSelectP = std::unique_ptr<SqlSelect>;

class SqlExprList : public mep_cxx::OwnedPtrList<SqlExpr> {
public:
    SqlExprList() : OwnedPtrList{} {}
    ~SqlExprList();
    SqlExprList(const SqlExprList &) = delete;
    SqlExprList &operator=(const SqlExprList &) = delete;
    SqlExprList(SqlExprList &&other) noexcept : SqlExprList() { swap(other); }
    SqlExprList &operator=(SqlExprList &&other) noexcept;

private:
    void swap(SqlExprList &other) noexcept {
        std::swap(items, other.items);
        std::swap(len, other.len);
        std::swap(cap, other.cap);
    }
};

static_assert(sizeof(SqlExprList) == sizeof(SqlExprListStorage));
static_assert(alignof(SqlExprList) == alignof(SqlExprListStorage));

struct SqlOrderTerm {
    SqlExprP expr;
};

struct SqlWindowSpec : SqlAstSpan, SqlAstAllocation {
    SqlWindowSpec() : SqlAstSpan SQL_AST_SPAN_INIT {}
    SqlName base;  // `OVER (w ORDER BY ...)`: the window it extends
    SqlExprList partition;
    SqlAstList<SqlOrderTerm> order;
    SqlExprList frame;  // the frame bounds' expressions
};

struct SqlWindowDef {
    SqlName name;
    SqlWindowSpec spec;
};

struct SqlExpr : SqlExprFields, SqlAstAllocation {
    SqlExpr() : SqlExprFields SQL_EXPR_FIELDS_INIT {}
    using Kind = SqlExprKind;
    static constexpr Kind Literal = SQL_EXPR_LITERAL;
    static constexpr Kind Variable = SQL_EXPR_VARIABLE;
    static constexpr Kind Column = SQL_EXPR_COLUMN;
    static constexpr Kind Func = SQL_EXPR_FUNC;
    static constexpr Kind Unary = SQL_EXPR_UNARY;
    static constexpr Kind Binary = SQL_EXPR_BINARY;
    static constexpr Kind Between = SQL_EXPR_BETWEEN;
    static constexpr Kind Like = SQL_EXPR_LIKE;
    static constexpr Kind In = SQL_EXPR_IN;
    static constexpr Kind Is = SQL_EXPR_IS;
    static constexpr Kind Postfix = SQL_EXPR_POSTFIX;
    static constexpr Kind Collate = SQL_EXPR_COLLATE;
    static constexpr Kind Cast = SQL_EXPR_CAST;
    static constexpr Kind Case = SQL_EXPR_CASE;
    static constexpr Kind Exists = SQL_EXPR_EXISTS;
    static constexpr Kind Subquery = SQL_EXPR_SUBQUERY;
    static constexpr Kind Row = SQL_EXPR_ROW;
    static constexpr Kind Paren = SQL_EXPR_PAREN;
    static constexpr Kind Raise = SQL_EXPR_RAISE;
    SqlName db, table, column;
    SqlName func;
    SqlExprList args;
    SqlSelectP select;
    SqlName in_db, in_table;
    SqlAstList<SqlOrderTerm> order;  // aggregate ORDER BY
    SqlExprP filter;
    std::unique_ptr<SqlWindowSpec> over;
    SqlName over_name;
    SqlName collation;
    SqlAstString type;  // CAST's type, words joined by one space
};

inline SqlExprList::~SqlExprList() {
    clear();
    std::free(items);
}

inline SqlExprList &SqlExprList::operator=(SqlExprList &&other) noexcept {
    if (this != &other) {
        SqlExprList old(std::move(*this));
        swap(other);
    }
    return *this;
}

struct SqlCte : SqlAstSpan {
    SqlCte() : SqlAstSpan SQL_AST_SPAN_INIT {}
    SqlName name;
    SqlNames columns;
    SqlSelectP select;
};

struct SqlWith : SqlWithFields, SqlAstAllocation {
    SqlWith() : SqlWithFields SQL_WITH_FIELDS_INIT {}
    SqlAstList<SqlCte> ctes;
};

struct SqlResultCol : SqlResultFields {
    SqlResultCol() : SqlResultFields SQL_RESULT_FIELDS_INIT {}
    SqlExprP expr;   // null for * and t.*
    SqlName alias;
    SqlName star_table;  // t.*
};

struct SqlFromItem : SqlFromFields {
    SqlFromItem() : SqlFromFields SQL_FROM_FIELDS_INIT {}
    using Kind = SqlFromKind;
    static constexpr Kind Table = SQL_FROM_KIND_TABLE;
    static constexpr Kind TableFunc = SQL_FROM_KIND_TABLE_FUNC;
    static constexpr Kind Subquery = SQL_FROM_KIND_SUBQUERY;
    static constexpr Kind Group = SQL_FROM_KIND_GROUP;
    SqlName db, name, alias;
    SqlExprList args;  // table-valued function arguments
    SqlSelectP select;
    SqlAstList<SqlFromItem> group;  // `(a JOIN b)`
    SqlExprP on;
    SqlNames using_cols;
    SqlName indexed;  // INDEXED BY name
};

struct SqlCore : SqlCoreFields {
    SqlCore() : SqlCoreFields SQL_CORE_FIELDS_INIT {}
    SqlAstList<SqlExprList> rows;  // VALUES
    SqlAstList<SqlResultCol> cols;
    SqlAstList<SqlFromItem> from;
    SqlExprP where;
    SqlExprList group;
    SqlExprP having;
    SqlAstList<SqlWindowDef> windows;
    SqlAstList<SqlOrderTerm> order;
    SqlExprP limit, offset;
};

struct SqlSelect : SqlAstSpan, SqlAstAllocation {
    SqlSelect() : SqlAstSpan SQL_AST_SPAN_INIT {}
    std::unique_ptr<SqlWith> with;
    SqlAstList<SqlCore> cores;
};

struct SqlColumnDef : SqlColumnFields, SqlAstAllocation {
    SqlColumnDef() : SqlColumnFields SQL_COLUMN_FIELDS_INIT {}
    SqlName name;
    SqlAstString type;  // declared type words joined by one space ("" when absent)
    SqlExprList exprs;  // DEFAULT (...), CHECK (...), AS (...)
    SqlName ref_table;
    SqlNames ref_cols;
    SqlName collation;
};

struct SqlTableConstraint : SqlConstraintFields {
    SqlTableConstraint() : SqlConstraintFields SQL_CONSTRAINT_FIELDS_INIT {}
    using Kind = SqlTableConstraintKind;
    static constexpr Kind PrimaryKey = SQL_TABLE_KIND_PRIMARY_KEY;
    static constexpr Kind Unique = SQL_TABLE_KIND_UNIQUE;
    static constexpr Kind Check = SQL_TABLE_KIND_CHECK;
    static constexpr Kind ForeignKey = SQL_TABLE_KIND_FOREIGN_KEY;
    static constexpr Kind Name = SQL_TABLE_KIND_NAME;
    SqlName name;
    SqlAstList<SqlOrderTerm> terms;  // PRIMARY KEY / UNIQUE columns
    SqlExprP check;
    SqlNames cols;  // FOREIGN KEY (cols)
    SqlName ref_table;
    SqlNames ref_cols;
};

struct SqlSetItem {
    SqlNames cols;
    SqlExprP value;
};

struct SqlUpsert : SqlUpsertFields {
    SqlUpsert() : SqlUpsertFields SQL_UPSERT_FIELDS_INIT {}
    SqlAstList<SqlOrderTerm> target;
    SqlExprP target_where;
    SqlAstList<SqlSetItem> set;
    SqlExprP where;
};

struct SqlStmt : SqlStatementFields, SqlAstAllocation {
    SqlStmt() : SqlStatementFields SQL_STATEMENT_FIELDS_INIT {}
    using Kind = SqlStatementKind;
    static constexpr Kind Empty = SQL_STMT_EMPTY;
    static constexpr Kind Select = SQL_STMT_SELECT;
    static constexpr Kind Insert = SQL_STMT_INSERT;
    static constexpr Kind Update = SQL_STMT_UPDATE;
    static constexpr Kind Delete = SQL_STMT_DELETE;
    static constexpr Kind CreateTable = SQL_STMT_CREATE_TABLE;
    static constexpr Kind CreateView = SQL_STMT_CREATE_VIEW;
    static constexpr Kind CreateIndex = SQL_STMT_CREATE_INDEX;
    static constexpr Kind CreateTrigger = SQL_STMT_CREATE_TRIGGER;
    static constexpr Kind CreateVirtualTable = SQL_STMT_CREATE_VIRTUAL_TABLE;
    static constexpr Kind DropTable = SQL_STMT_DROP_TABLE;
    static constexpr Kind DropView = SQL_STMT_DROP_VIEW;
    static constexpr Kind DropIndex = SQL_STMT_DROP_INDEX;
    static constexpr Kind DropTrigger = SQL_STMT_DROP_TRIGGER;
    static constexpr Kind AlterTable = SQL_STMT_ALTER_TABLE;
    static constexpr Kind Pragma = SQL_STMT_PRAGMA;
    static constexpr Kind Begin = SQL_STMT_BEGIN;
    static constexpr Kind Commit = SQL_STMT_COMMIT;
    static constexpr Kind Rollback = SQL_STMT_ROLLBACK;
    static constexpr Kind Savepoint = SQL_STMT_SAVEPOINT;
    static constexpr Kind Release = SQL_STMT_RELEASE;
    static constexpr Kind Attach = SQL_STMT_ATTACH;
    static constexpr Kind Detach = SQL_STMT_DETACH;
    static constexpr Kind Vacuum = SQL_STMT_VACUUM;
    static constexpr Kind Reindex = SQL_STMT_REINDEX;
    static constexpr Kind Analyze = SQL_STMT_ANALYZE;
    std::unique_ptr<SqlWith> with;
    SqlSelectP select;  // SELECT; INSERT ... SELECT; CREATE VIEW/TABLE ... AS; a trigger's SELECT
    SqlName db, name, alias;  // the table/view/index/trigger the statement is about
    SqlNames columns;  // INSERT (cols) / CREATE VIEW v(cols) / UPDATE OF cols
    // CREATE TABLE
    SqlAstList<SqlColumnDef> coldefs;
    SqlAstList<SqlTableConstraint> constraints;
    // INSERT / UPDATE / DELETE
    SqlAstList<SqlSetItem> set;
    SqlAstList<SqlFromItem> from;
    SqlExprP where;
    SqlAstList<SqlResultCol> returning;
    SqlAstList<SqlUpsert> upserts;
    SqlAstList<SqlOrderTerm> order;
    SqlExprP limit, offset;
    // CREATE INDEX: name ON on_table(index_terms) WHERE where
    SqlName on_db, on_table;
    SqlAstList<SqlOrderTerm> index_terms;
    // CREATE TRIGGER
    SqlAstList<SqlStmt> body;
    SqlExprP when;
    // CREATE VIRTUAL TABLE name USING module(args)
    SqlName module;
    SqlAstList<SqlTokenPair> module_args;  // token ranges, inclusive
    // ALTER TABLE
    using AlterOp = SqlAlterKind;
    static constexpr AlterOp AlterNone = SQL_ALTER_KIND_ALTER_NONE;
    static constexpr AlterOp RenameTable = SQL_ALTER_KIND_RENAME_TABLE;
    static constexpr AlterOp RenameColumn = SQL_ALTER_KIND_RENAME_COLUMN;
    static constexpr AlterOp AddColumn = SQL_ALTER_KIND_ADD_COLUMN;
    static constexpr AlterOp DropColumn = SQL_ALTER_KIND_DROP_COLUMN;
    static constexpr AlterOp OtherAlter = SQL_ALTER_KIND_OTHER_ALTER;
    SqlName column, new_name;
    std::unique_ptr<SqlColumnDef> add_column;
    // PRAGMA name [= value | (value)]
    // ATTACH expr AS expr / DETACH expr / VACUUM INTO expr / generic expressions
    SqlExprList exprs;
};

struct SqlSyntaxError : SqlSyntaxLocation {
    SqlSyntaxError() : SqlSyntaxLocation{-1, -1, true, -1} {}
    SqlAstString message;  // SQLite's wording
};

// Owns a C array of trivial parse records.
template <typename Storage>
class SqlParseArray : public Storage {
public:
    SqlParseArray() : Storage{} {}
    ~SqlParseArray() { std::free(this->items); }
    SqlParseArray(const SqlParseArray &) = delete;
    SqlParseArray &operator=(const SqlParseArray &) = delete;
    SqlParseArray(SqlParseArray &&other) noexcept : Storage(std::exchange(static_cast<Storage &>(other), {})) {}
    SqlParseArray &operator=(SqlParseArray &&other) noexcept {
        if (this != &other) {
            std::free(this->items);
            static_cast<Storage &>(*this) = std::exchange(static_cast<Storage &>(other), {});
        }
        return *this;
    }

    size_t size() const { return this->len; }
    bool empty() const { return this->len == 0; }
    auto *data() { return this->items; }
    const auto *data() const { return this->items; }
    auto *begin() { return data(); }
    auto *end() { return data() + size(); }
    const auto *begin() const { return data(); }
    const auto *end() const { return data() + size(); }
    auto &operator[](size_t i) { return this->items[i]; }
    const auto &operator[](size_t i) const { return this->items[i]; }
};

struct SqlParse {
    SqlAstString text;
    SqlParseArray<SqlLexTokens> tokens;  // no Space tokens; ends with Eof
    SqlParseArray<SqlChunks> chunks;
    SqlAstList<SqlStmt> stmts;
    SqlAstList<SqlSyntaxError> errors;
    // Every type name's tokens, inclusive (column definitions and CAST ... AS type).
    SqlParseArray<SqlTypeSpans> type_spans;
    // The token text.
    std::string_view Text(int tok) const;
    std::string Upper(int tok) const;
};

/** @brief Tokenizes, cuts into statements and parses a whole script. */
SqlParse SqlParseScript(std::string_view text);

/**
 * @brief The text with the sqlite3 shell's dot-command lines (`.headers on`: a line starting with `.` where no
 *        statement is pending) blanked to spaces, so offsets stay put and the parser never sees them.
 */
std::string SqlBlankDotCommands(std::string_view text);

/** @brief Whether a line is one the sqlite3 shell would read as a dot-command, were no statement pending. */
bool SqlIsDotCommandLine(std::string_view line);

/** @brief Whether SQL text leaves no statement pending (nothing but complete statements and comments). */
bool SqlSettled(std::string_view text);

#endif  // MEP_SQL_AST_H
