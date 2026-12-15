#ifndef MEP_SQL_LSP_INDEX_H
#define MEP_SQL_LSP_INDEX_H

// The semantic index mep-sql-lsp's features read (internal to sql_lsp*.cpp):
// every name occurrence in the document, each tied to the thing it names --
// a schema object, one of its columns, a CTE, a CTE column, a FROM alias, a
// result-column alias or a named window -- plus the diagnostics the
// resolution found along the way. Built by sql_lsp_analysis.cpp.

#include <string>
#include <vector>

#include "sql_ast.h"
#include "sql_lsp.h"
#include "sql_lsp_index_core.h"

struct SqlIdxTarget : SqlIdxTargetFields {
    SqlIdxTarget() : SqlIdxTargetFields SQL_IDX_TARGET_FIELDS_INIT {}
    using Kind = SqlIdxTargetKind;
    static constexpr Kind Object = SQL_IDX_OBJECT, Column = SQL_IDX_COLUMN, Cte = SQL_IDX_CTE,
                          CteColumn = SQL_IDX_CTE_COLUMN, Alias = SQL_IDX_ALIAS, ResultAlias = SQL_IDX_RESULT_ALIAS,
                          Window = SQL_IDX_WINDOW;
    SqlAstString key;    // Two occurrences name the same thing iff their targets' keys match.
    SqlAstString name;
    SqlAstString type;   // A column's declared type.
    SqlAstString table;  // A column's or alias's table.
    const SqlLspObject *object = nullptr;
    std::vector<std::string> columns;  // A CTE's or alias's columns, for hover.
};

struct SqlIndexCalls : SqlIdxCalls {
    SqlIndexCalls() : SqlIdxCalls{} {}
    ~SqlIndexCalls() { sql_index_calls_free(this); }
    SqlIndexCalls(const SqlIndexCalls &) = delete;
    SqlIndexCalls &operator=(const SqlIndexCalls &) = delete;
    SqlIndexCalls(SqlIndexCalls &&other) noexcept : SqlIdxCalls(std::exchange(static_cast<SqlIdxCalls &>(other), {})) {}
    SqlIndexCalls &operator=(SqlIndexCalls &&other) noexcept {
        if (this != &other) {
            sql_index_calls_free(this);
            static_cast<SqlIdxCalls &>(*this) = std::exchange(static_cast<SqlIdxCalls &>(other), {});
        }
        return *this;
    }
};

struct SqlIndex {
    SqlParse parse;
    SqlLineIndex lines{std::string_view()};
    std::vector<SqlLspObject> local;  // the document's own DDL
    SqlAstList<SqlIdxTarget> targets;
    SqlParseArray<SqlIdxOccurrences> occs;
    SqlIndexCalls calls;
    std::vector<SqlLspDiagnostic> diags;  // semantic diagnostics (syntax errors are added by the caller)

    SqlLspRange RangeOf(int tok) const;
    /** @brief The occurrence whose token covers (line, col), or -1. */
    int OccAt(int line, int col) const;
    /** @brief The token covering (line, col) (a name's end counts), or -1. */
    int TokAt(int line, int col) const;
};

/** @brief Joins lines with '\n'. */
std::vector<SqlLspObject> SqlLspSchemaScriptObjects(std::string_view script, const std::string &origin);
std::string SqlJoinLines(const std::vector<std::string> &lines);

/** @brief Parses the document and resolves every name in it. */
SqlIndex SqlBuildIndex(const std::vector<std::string> &lines, const SqlLspContext &ctx);

/** @brief Lower-cases ASCII. */
std::string SqlLower(const std::string &s);

/** @brief The schema objects of a parsed script (CREATE / ALTER applied in order; a re-created name unions). */
std::vector<SqlLspObject> SqlObjectsOf(const SqlParse &p, const SqlLineIndex &li, const std::string &origin,
                                       const std::string &uri);

/** @brief The columns a table-valued function in FROM yields (json_each, generate_series, pragma_*), if known. */
bool SqlTableFunctionColumns(const std::string &name, std::vector<std::string> *cols);

/** @brief Whether a table name is one SQLite itself provides (sqlite_schema, sqlite_sequence, ...). */
bool SqlIsSystemTable(const std::string &lower_name);

#endif  // MEP_SQL_LSP_INDEX_H
