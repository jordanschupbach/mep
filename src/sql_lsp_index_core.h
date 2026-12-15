#ifndef MEP_SQL_LSP_INDEX_CORE_H
#define MEP_SQL_LSP_INDEX_CORE_H

#include "base/map.h"
#include "sql_ast_types.h"
#include "sql_lex.h"
#include "sql_lsp_names.h"
#include "sql_lsp_schema.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct SqlIdxOcc {
    int tok, target;
    bool is_def, is_write;
} SqlIdxOcc;

typedef ARRAY(SqlIdxOcc) SqlIdxOccurrences;

typedef struct SqlSignatureLine {
    StrView label;
    size_t first_parameter, parameter_count;
} SqlSignatureLine;

typedef struct SqlSignatureScan {
    ARRAY(SqlSignatureLine) signatures;
    ARRAY(StrView) parameters;
    const char *documentation;
    int active_param, active_signature;
} SqlSignatureScan;

bool sql_index_signature(StrView prefix, SqlSignatureScan *scan);
void sql_index_signature_free(SqlSignatureScan *scan);

typedef struct SqlCompletionSource {
    int name, alias;
} SqlCompletionSource;

typedef struct SqlCompletionCte {
    int name;
    size_t first_column, column_count;
} SqlCompletionCte;

typedef struct SqlCompletionScope {
    ARRAY(SqlCompletionSource) sources;
    ARRAY(SqlCompletionCte) ctes;
    ARRAY(int) columns;
} SqlCompletionScope;

void sql_index_completion_scan(const SqlLexTokens *tokens, int first, int end, SqlCompletionScope *scope);
void sql_index_completion_free(SqlCompletionScope *scope);
void sql_index_type_hover(Str *out, const SqlLexTokens *tokens, StrView source, SqlTypeSpan span,
                          size_t rowid_notes);
bool sql_index_type_is_integer(StrView type);
void sql_index_function_hover(Str *out, const SqlLspFunction *function);

typedef struct SqlFoldRange {
    int start_line, end_line;
    bool comment;
} SqlFoldRange;

typedef ARRAY(SqlFoldRange) SqlFoldRanges;
void sql_index_folds(StrView text, SqlFoldRanges *folds);

int sql_index_chunk_at(const SqlChunks *chunks, int offset);
bool sql_index_name_token(const SqlLexTokens *tokens, int token);

int sql_index_token_at(const SqlLexTokens *tokens, int offset);
int sql_index_occurrence_at(const SqlLexTokens *tokens, const SqlIdxOccurrences *occurrences, int offset);
void sql_index_references(const SqlIdxOccurrences *occurrences, int target, int declaration,
                          SqlIdxOccurrences *references);
void sql_index_quote_name(Str *out, StrView name);
void sql_index_add_occurrence(SqlIdxOccurrences *occurrences, int token, int target, bool definition, bool write);
bool sql_index_system_table(StrView name);
const char *const *sql_index_table_function(StrView name, size_t *count);

typedef enum SqlIdxTargetKind {
    SQL_IDX_OBJECT, SQL_IDX_COLUMN, SQL_IDX_CTE, SQL_IDX_CTE_COLUMN,
    SQL_IDX_ALIAS, SQL_IDX_RESULT_ALIAS, SQL_IDX_WINDOW
} SqlIdxTargetKind;

typedef struct SqlIdxTargetFields {
    SqlIdxTargetKind kind;
    int column, decl_tok;
    bool local;
} SqlIdxTargetFields;

#define SQL_IDX_TARGET_FIELDS_INIT {SQL_IDX_OBJECT, -1, -1, false}

typedef struct SqlIdxCall {
    int tok, argc;
    Str name;
} SqlIdxCall;

typedef ARRAY(SqlIdxCall) SqlIdxCalls;

int sql_index_intern_target(StrMap *targets, StrView key, int new_index);
void sql_index_add_call(SqlIdxCalls *calls, int token, StrView name, int argc);
void sql_index_calls_free(SqlIdxCalls *calls);

typedef struct SqlStatementVisit {
    const void *statement;
    const SqlStatementFields *fields;
} SqlStatementVisit;

typedef SqlStatementVisit (*SqlStatementAtFn)(const void *statements, size_t index);
typedef void (*SqlAnalyzeStatementFn)(void *context, const void *statement, int first);

void sql_index_analyze_script(const void *statements, size_t count, SqlStatementAtFn statement_at,
                              SqlAnalyzeStatementFn analyze, void *context);
bool sql_schema_kind_supplies_tables(SqlSchemaObjectKind kind);
typedef struct SqlSchemaLookup {
    StrMap objects, virtual_tables;
    Str key;
} SqlSchemaLookup;

bool sql_schema_reports_unknown(const SqlSchemaLookup *lookup, StrView normalized_name,
                                bool report, bool alternate_database, bool schema_known);

void sql_schema_lookup_init(SqlSchemaLookup *lookup);
void sql_schema_lookup_free(SqlSchemaLookup *lookup);
void sql_schema_lookup_add(SqlSchemaLookup *lookup, StrView name, const void *object, bool virtual_table);
const void *sql_schema_lookup_find(SqlSchemaLookup *lookup, StrView name);
bool sql_schema_lookup_is_shadow(const SqlSchemaLookup *lookup, StrView lower_name);
bool sql_schema_column_visible(bool local, int statement, int added, int dropped);

typedef struct SqlVirtualColumn {
    Str name;
    int token;
    bool hidden;
} SqlVirtualColumn;

typedef ARRAY(SqlVirtualColumn) SqlVirtualColumns;

bool sql_index_virtual_columns(const SqlLexTokens *tokens, StrView source, StrView module, StrView table,
                               const SqlTokenPair *arguments, size_t count, SqlVirtualColumns *columns);
void sql_index_virtual_columns_free(SqlVirtualColumns *columns);

typedef enum SqlOutlineKind {
    SQL_OUTLINE_METHOD = 6,
    SQL_OUTLINE_INTERFACE = 11,
    SQL_OUTLINE_FUNCTION = 12,
    SQL_OUTLINE_KEY = 20,
    SQL_OUTLINE_STRUCT = 23,
    SQL_OUTLINE_EVENT = 24,
} SqlOutlineKind;

SqlOutlineKind sql_index_outline_statement(const SqlLexTokens *tokens, StrView source,
                                           const SqlStatementFields *statement, int name_token,
                                           StrView name, StrView related_name, bool has_select_source,
                                           Str *label, Str *detail, int *selection);

void sql_index_format_diagnostic(Str *out, StrView path, SqlByteRange range, int severity,
                                 StrView code, StrView message);
bool sql_index_diagnostic_fails(int severity);

typedef ARRAY(StrView) SqlDocumentLines;

SqlSchemaObjectKind sql_schema_declared_kind(SqlStatementKind kind, bool broken);

typedef struct SqlSchemaResultName {
    StrView name;
    int token;
} SqlSchemaResultName;

SqlSchemaResultName sql_schema_result_name(const SqlLexTokens *tokens, StrView text, int first, int last,
                                           SqlSchemaResultName alias, SqlSchemaResultName column);

typedef struct SqlResolveSource {
    StrView qualifier;
    int qualifier_target;
    size_t column_count;
    bool known, rowid;
    const StrMap *merged;
} SqlResolveSource;

typedef struct SqlResolveColumn {
    StrView name;
    int target;
} SqlResolveColumn;

typedef SqlResolveSource (*SqlResolveSourceFn)(const void *context, size_t source);
typedef SqlResolveColumn (*SqlResolveColumnFn)(const void *context, size_t source, size_t column);

typedef struct SqlResolveMatch {
    int target, qualifier_target, hits;
    bool matched_source, known_source, rowid;
} SqlResolveMatch;

bool sql_index_is_rowid(StrView name);
SqlResolveMatch sql_index_resolve_scope(const void *context, size_t count, StrView qualifier, StrView name,
                                       SqlResolveSourceFn source_at, SqlResolveColumnFn column_at);

typedef struct SqlSchemaViewSource {
    StrView qualifier;
    const void *object;
    bool columns_known;
} SqlSchemaViewSource;

typedef ARRAY(const void *) SqlSchemaViewObjects;

bool sql_schema_view_sources(const SqlSchemaViewSource *sources, size_t count, StrView qualifier,
                             SqlSchemaViewObjects *expanded);

typedef enum SqlFunctionProblem {
    SQL_FUNCTION_OK, SQL_FUNCTION_UNKNOWN, SQL_FUNCTION_ARITY,
} SqlFunctionProblem;

SqlFunctionProblem sql_index_check_function(Str *message, StrView name, int argc);
typedef struct SqlAggregateNode {
    StrView function;
    size_t children;
    int token;
    bool has_over;
} SqlAggregateNode;

typedef struct SqlAggregateWalk {
    SqlAggregateNode (*node)(const void *expr);
    const void *(*child)(const void *expr, size_t index);
    void (*report)(void *context, int token, StrView message);
} SqlAggregateWalk;

void sql_index_check_aggregates(const void *expr, StrView clause, const SqlAggregateWalk *walk, void *context);
const char *sql_index_null_comparison(SqlTokenKind op, bool has_null);

typedef struct SqlDiagnosticOrder {
    int line, column;
    StrView message;
    size_t index;
} SqlDiagnosticOrder;

size_t sql_index_order_diagnostics(SqlDiagnosticOrder *items, size_t count);
int sql_index_diagnostic_token(const SqlLexTokens *tokens, int token);

typedef struct SqlSchemaNames {
    StrMap indices;
    Str key;
} SqlSchemaNames;

void sql_schema_names_init(SqlSchemaNames *names);
void sql_schema_names_free(SqlSchemaNames *names);
void sql_schema_names_copy(SqlSchemaNames *dest, const SqlSchemaNames *source);
bool sql_schema_names_add(SqlSchemaNames *names, StrView name, size_t index);
size_t sql_schema_names_find(SqlSchemaNames *names, StrView name);
StrView sql_index_statement_sql(const SqlLexTokens *tokens, StrView text, int first, int last);

typedef ARRAY(int) SqlJoinTargets;

void sql_index_matching_columns(const SqlResolveColumn *columns, size_t count, StrView name,
                                SqlJoinTargets *targets);
bool sql_index_view_width(Str *message, StrView name, size_t explicit_columns, size_t actual, bool known);
const char *sql_index_drop_object_label(SqlStatementKind kind);
bool sql_index_alter_references_column(SqlAlterKind kind);
bool sql_index_pragma_table_argument(StrView pragma);

bool sql_index_write_targets(const SqlResolveColumn *columns, size_t count, StrView name, bool known,
                             SqlJoinTargets *targets);
typedef const SqlSchemaColumnFields *(*SqlSchemaColumnFieldsFn)(const void *context, size_t index);
int sql_index_insertable(const SqlSchemaObjectFields *object, bool local, int statement, size_t count,
                         const void *context, SqlSchemaColumnFieldsFn column_at);
bool sql_index_insert_count(Str *message, StrView table, int want, size_t actual, bool known,
                            size_t select_cores, bool explicit_columns);

typedef struct SqlResultWidth {
    size_t count;
    bool seen, known;
} SqlResultWidth;

bool sql_index_width_mismatch(SqlResultWidth *first, size_t count, bool known);

typedef struct SqlCteReferences {
    size_t count;
} SqlCteReferences;

size_t sql_index_cte_reference_snapshot(const SqlCteReferences *refs);
void sql_index_cte_reference_add(SqlCteReferences *refs);
void sql_index_cte_reference_restore(SqlCteReferences *refs, size_t snapshot);
bool sql_index_cte_unused(const SqlCteReferences *refs);
void sql_index_cte_width_message(Str *out, StrView name, size_t values, size_t columns);

typedef ARRAY(size_t) SqlScopeCteIndices;

bool sql_index_declare_cte(SqlSchemaNames *names, SqlScopeCteIndices *order, StrView name, size_t index);

void sql_index_join_natural(const SqlResolveColumn *right, size_t count, SqlSchemaNames *left,
                            SqlSchemaNames *merged);
bool sql_index_join_using(const SqlResolveColumn *right, size_t count, SqlSchemaNames *left,
                                 SqlSchemaNames *merged, StrView name, bool left_known, bool right_known,
                                 SqlJoinTargets *targets);

typedef struct SqlAlterColumn {
    StrView name;
    int dropped_at;
} SqlAlterColumn;

typedef struct SqlAlterColumnsResult {
    bool append;
    int inherited_from;
} SqlAlterColumnsResult;

SqlAlterColumnsResult sql_index_alter_columns(SqlAlterColumn *columns, size_t count, SqlAlterKind action,
                                              StrView old_name, StrView new_name, int statement);

typedef struct SqlDatabaseHeaderView {
    StrView path;
    int line, column, end_column;
    bool found;
} SqlDatabaseHeaderView;

SqlDatabaseHeaderView sql_index_database_header(const StrView *lines, size_t count);
void sql_index_append_schema_sql(Str *script, StrView sql);

void sql_index_split_lines(StrView text, bool trim_cr, SqlDocumentLines *lines);
bool sql_index_format_edit(const StrView *lines, size_t count, StrView formatted,
                           SqlByteRange *range, Str *replacement);

#ifdef __cplusplus
}
#endif

#endif
