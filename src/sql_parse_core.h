#ifndef MEP_SQL_PARSE_CORE_H
#define MEP_SQL_PARSE_CORE_H

#include "base/array.h"
#include "sql_ast_types.h"
#include "sql_lex.h"

#ifdef __cplusplus
extern "C" {
#endif

enum SqlPrecedence {
    kOr = 1, kAnd, kNot, kEq, kCmp, kEscape, kBit, kAdd, kMul, kConcat, kCollate, kUnary
};

typedef struct SqlChunkScan {
    int state, first, start;
} SqlChunkScan;

typedef struct SqlParseTokenRef {
    int index;
    SqlTokenKind type;
} SqlParseTokenRef;

typedef struct SqlParseCursor {
    ARRAY(SqlParseTokenRef) significant;
    size_t pos;
    int eof_index;
} SqlParseCursor;

void sql_cursor_add(SqlParseCursor *cursor, int index, SqlTokenKind type);
void sql_cursor_free(SqlParseCursor *cursor);
SqlParseTokenRef sql_cursor_peek(const SqlParseCursor *cursor, size_t ahead);
int sql_cursor_last(const SqlParseCursor *cursor);
int sql_cursor_advance(SqlParseCursor *cursor);
bool sql_cursor_accept(SqlParseCursor *cursor, SqlTokenKind type);
void sql_parse_syntax_message(Str *out, SqlTokenKind type, StrView text);
bool sql_parse_action_is_syntax(StrView message);

typedef enum SqlStatementStatus {
    SQL_STATEMENT_OK, SQL_STATEMENT_SYNTAX, SQL_STATEMENT_FATAL
} SqlStatementStatus;

bool sql_parse_chunk(SqlParseCursor *cursor, void *context,
                     SqlStatementStatus (*statement)(void *), bool (*recover)(void *, int));
void sql_scan_script(StrView text, SqlLexTokens *tokens, SqlChunks *chunks);
void sql_parse_type_span(SqlTypeSpans *spans, int first, int last);
bool sql_chunk_next(SqlChunkScan *scan, SqlLexToken token, int index, SqlChunk *bounds);
bool sql_parse_id(SqlTokenKind type);
bool sql_parse_ids(SqlTokenKind type);
bool sql_parse_idj(SqlTokenKind type);
bool sql_parse_nm(SqlTokenKind type);
bool sql_parse_term(SqlTokenKind type);
typedef enum SqlInfixAction {
    SQL_INFIX_BINARY, SQL_INFIX_EQUALITY, SQL_INFIX_COLLATION
} SqlInfixAction;

bool sql_parse_infix_loop(SqlParseCursor *cursor, int min_prec, bool no_top_and, void *context,
                          bool (*apply)(void *, SqlInfixAction, int, int));
int sql_parse_infix(SqlTokenKind type, int min_prec, bool no_top_and);
void sql_parse_qnumber_error(Str *error, StrView token);
bool sql_is_dot_command_line(StrView line);
bool sql_shell_settled(StrView text, bool (*has_incomplete_parse)(StrView));
void sql_blank_dot_commands(Str *out, StrView text, bool (*has_incomplete_parse)(StrView));
typedef enum SqlTableItemNext {
    SQL_TABLE_ITEMS_END, SQL_TABLE_COLUMN_NEXT, SQL_TABLE_CONSTRAINT_NEXT
} SqlTableItemNext;

SqlTableItemNext sql_parse_table_item_next(SqlParseCursor *cursor);
bool sql_parse_type(SqlParseCursor *cursor, bool column, void *context, StrView (*text)(void *, int),
                    Str *type, int *first, int *last);
bool sql_parse_resolve_type(SqlParseCursor *cursor);
bool sql_parse_on_conflict(SqlParseCursor *cursor);
void sql_parse_sort_order(SqlParseCursor *cursor);
bool sql_parse_initially(SqlParseCursor *cursor);
bool sql_parse_reference_args(SqlParseCursor *cursor);
bool sql_parse_table_options(SqlParseCursor *cursor, void *context, StrView (*text)(void *, int),
                             bool *without_rowid, bool *strict, int *action_token, int *bad_name);
bool sql_parse_trigger_event(SqlParseCursor *cursor, int *time, int *event, bool *column_list);
typedef enum SqlTriggerPart {
    SQL_TRIGGER_WHEN, SQL_TRIGGER_QUERY, SQL_TRIGGER_DML, SQL_TRIGGER_COMPLETE
} SqlTriggerPart;

bool sql_parse_trigger_body(SqlParseCursor *cursor, int *begin, void *context,
                            bool (*apply)(void *, SqlTriggerPart, int));
bool sql_parse_trigger_target(SqlParseCursor *cursor, int *db, int *table);
bool sql_parse_indexed_opt(SqlParseCursor *cursor);
typedef struct SqlParseJoin {
    int first, last;
    bool comma, natural, outer_side;
} SqlParseJoin;

typedef enum SqlFromPart {
    SQL_FROM_SUBQUERY, SQL_FROM_GROUP, SQL_FROM_ARGUMENTS, SQL_FROM_ON, SQL_FROM_USING
} SqlFromPart;

typedef struct SqlFromSyntax {
    int db, name, alias, indexed, last;
    bool table_function;
} SqlFromSyntax;

bool sql_parse_from_item(SqlParseCursor *cursor, SqlFromSyntax *syntax, void *context,
                         bool (*apply)(void *, SqlFromPart));
typedef struct SqlResultSyntax {
    int first, last, table, alias;
    bool star;
} SqlResultSyntax;

bool sql_parse_result_list(SqlParseCursor *cursor, void *context, bool (*expression)(void *),
                           bool (*commit)(void *, SqlResultSyntax));
bool sql_parse_from_list(SqlParseCursor *cursor, void *context, bool (*item)(void *, SqlParseJoin),
                         StrView (*text)(void *, int), Str *error, int *error_token);
bool sql_parse_join(SqlParseCursor *cursor, SqlParseJoin *join, void *context,
                    StrView (*text)(void *, int), Str *action_error);
bool sql_parse_expression_list(SqlParseCursor *cursor, bool sort, void *context,
                               bool (*parse)(void *), bool (*commit)(void *));
typedef enum SqlWindowPart {
    SQL_WINDOW_PARTITION, SQL_WINDOW_ORDER, SQL_WINDOW_BOUND
} SqlWindowPart;

bool sql_parse_window(SqlParseCursor *cursor, int *base, void *context,
                      bool (*apply)(void *, SqlWindowPart));
bool sql_parse_name(SqlParseCursor *cursor, bool ids, int *token);
bool sql_parse_assignment_target(SqlParseCursor *cursor, int *db, int *name, int *alias);
bool sql_parse_window_list(SqlParseCursor *cursor, void *context,
                           bool (*specification)(void *), bool (*commit)(void *, int));
bool sql_parse_full_name(SqlParseCursor *cursor, int *db, int *name);
bool sql_parse_column_ref(SqlParseCursor *cursor, int *db, int *table, int *column);
bool sql_parse_name_list(SqlParseCursor *cursor, bool decorated, void *context,
                         bool (*name)(void *, int));
bool sql_parse_set_list(SqlParseCursor *cursor, void *context,
                        bool (*column)(void *, int), bool (*value)(void *));
typedef enum SqlFunctionPart {
    SQL_FUNCTION_ARGS, SQL_FUNCTION_ORDER, SQL_FUNCTION_FILTER, SQL_FUNCTION_WINDOW
} SqlFunctionPart;

typedef struct SqlFunctionSyntax {
    int function, last, window_name;
    bool star, distinct;
} SqlFunctionSyntax;

bool sql_parse_function(SqlParseCursor *cursor, SqlFunctionSyntax *syntax, void *context,
                        bool (*apply)(void *, SqlFunctionPart));
typedef enum SqlSelectClause {
    SQL_SELECT_COLUMNS, SQL_SELECT_FROM, SQL_SELECT_WHERE, SQL_SELECT_GROUP,
    SQL_SELECT_HAVING, SQL_SELECT_WINDOW, SQL_SELECT_ORDER, SQL_SELECT_LIMIT, SQL_SELECT_OFFSET, SQL_SELECT_VALUES_ROW
} SqlSelectClause;

bool sql_parse_select_clauses(SqlParseCursor *cursor, bool *distinct, bool *is_values, void *context,
                              bool (*apply)(void *, SqlSelectClause));

bool sql_parse_compound_query(SqlParseCursor *cursor, int *last, int *error_token, Str *error,
                              void *context, bool (*parse_core)(void *, int, bool *, bool *),
                              bool (*commit_core)(void *));
bool sql_parse_alias(SqlParseCursor *cursor, int *token);
bool sql_parse_result_star(SqlParseCursor *cursor, int *table);
typedef enum SqlDmlClause {
    SQL_DML_TARGET, SQL_DML_SET, SQL_DML_FROM, SQL_DML_WHERE, SQL_DML_RETURNING, SQL_DML_ORDER, SQL_DML_LIMIT, SQL_DML_OFFSET
} SqlDmlClause;

bool sql_parse_update_delete(SqlParseCursor *cursor, bool update, bool in_trigger, int *conflict,
                             void *context, bool (*apply)(void *, SqlDmlClause));
typedef enum SqlInsertPart {
    SQL_INSERT_TARGET, SQL_INSERT_COLUMNS, SQL_INSERT_SELECT, SQL_INSERT_UPSERT, SQL_INSERT_RETURNING
} SqlInsertPart;

bool sql_parse_insert(SqlParseCursor *cursor, bool in_trigger, bool *replace, int *conflict,
                      bool *default_values, void *context, bool (*apply)(void *, SqlInsertPart));
bool sql_parse_dml_conflict(SqlParseCursor *cursor, int *token);
typedef enum SqlUpsertPart {
    SQL_UPSERT_TARGET, SQL_UPSERT_TARGET_WHERE, SQL_UPSERT_SET, SQL_UPSERT_WHERE,
    SQL_UPSERT_COMPLETE, SQL_UPSERT_RETURNING
} SqlUpsertPart;

typedef struct SqlUpsertSpan {
    int first, last;
    bool update;
} SqlUpsertSpan;

bool sql_parse_upsert(SqlParseCursor *cursor, void *context,
                      bool (*apply)(void *, SqlUpsertPart, SqlUpsertSpan));
typedef enum SqlAlterAction {
    SQL_ALTER_NONE, SQL_ALTER_RENAME_TABLE, SQL_ALTER_RENAME_COLUMN, SQL_ALTER_ADD_COLUMN,
    SQL_ALTER_DROP_COLUMN, SQL_ALTER_OTHER, SQL_ALTER_CHECK
} SqlAlterAction;

typedef struct SqlAlterClause {
    SqlAlterAction action;
    int column, new_name;
} SqlAlterClause;

bool sql_parse_alter_header(SqlParseCursor *cursor, bool *table, int *db, int *name);
bool sql_parse_alter_check_end(SqlParseCursor *cursor);
bool sql_parse_query_core_ahead(const SqlParseCursor *cursor);
bool sql_parse_alter_clause(SqlParseCursor *cursor, SqlAlterClause *clause);
typedef enum SqlColumnPart {
    SQL_COLUMN_EXPRESSION, SQL_COLUMN_TERM, SQL_COLUMN_REFERENCE_COLUMNS,
    SQL_COLUMN_REFERENCE_TABLE, SQL_COLUMN_COLLATION
} SqlColumnPart;

typedef struct SqlColumnFlags {
    bool not_null, primary_key, autoincrement, unique, generated;
} SqlColumnFlags;

bool sql_parse_column_constraints(SqlParseCursor *cursor, SqlColumnFlags *flags, void *context,
                                  bool (*apply)(void *, SqlColumnPart, int));
typedef enum SqlTableConstraintPart {
    SQL_TABLE_CONSTRAINT_TERMS, SQL_TABLE_CONSTRAINT_CHECK, SQL_TABLE_CONSTRAINT_COLUMNS,
    SQL_TABLE_CONSTRAINT_REFERENCE_COLUMNS
} SqlTableConstraintPart;

typedef struct SqlTableConstraintSyntax {
    SqlTokenKind kind;
    int first, last, name, ref_table;
} SqlTableConstraintSyntax;

bool sql_parse_table_constraint(SqlParseCursor *cursor, SqlTableConstraintSyntax *syntax,
                                void *context, bool (*apply)(void *, SqlTableConstraintPart));
bool sql_parse_constraint_next(SqlParseCursor *cursor);
typedef struct SqlCreateHeader {
    SqlTokenKind kind;
    int db, name;
    bool temp, unique, virtual_table, if_not_exists;
} SqlCreateHeader;

bool sql_parse_drop_header(SqlParseCursor *cursor, SqlTokenKind *kind, int *db, int *name, bool *if_exists);
bool sql_parse_create_header(SqlParseCursor *cursor, SqlCreateHeader *header);
bool sql_parse_database_command(SqlParseCursor *cursor, int *db, int *name,
                                void *context, bool (*expression)(void *));
typedef enum SqlCreatePart {
    SQL_CREATE_QUERY, SQL_CREATE_COLUMN, SQL_CREATE_CONSTRAINTS, SQL_CREATE_VIEW_COLUMNS,
    SQL_CREATE_INDEX_TARGET, SQL_CREATE_INDEX_TERMS, SQL_CREATE_INDEX_WHERE
} SqlCreatePart;

bool sql_parse_create_body(SqlParseCursor *cursor, SqlTokenKind kind, void *context,
                           bool (*apply)(void *, SqlCreatePart, int));
typedef enum SqlCommand {
    SQL_COMMAND_INVALID, SQL_COMMAND_TRANSACTION, SQL_COMMAND_CREATE, SQL_COMMAND_DROP,
    SQL_COMMAND_QUERY, SQL_COMMAND_WITH, SQL_COMMAND_DML, SQL_COMMAND_DATABASE,
    SQL_COMMAND_PRAGMA, SQL_COMMAND_ALTER
} SqlCommand;

SqlCommand sql_parse_command(SqlParseCursor *cursor);
bool sql_parse_pragma(SqlParseCursor *cursor, int *db, int *name, int *first, int *last);
typedef enum SqlCtePart {
    SQL_CTE_COLUMNS, SQL_CTE_QUERY, SQL_CTE_COMPLETE
} SqlCtePart;

typedef struct SqlCteSpan {
    int name, last;
} SqlCteSpan;

bool sql_parse_with(SqlParseCursor *cursor, int *first, int *last, bool *recursive, void *context,
                    bool (*apply)(void *, SqlCtePart, SqlCteSpan));
bool sql_parse_statement_end(SqlParseCursor *cursor, int *last);
bool sql_parse_transaction_statement(SqlParseCursor *cursor, int *name);
bool sql_parse_exists_clause(SqlParseCursor *cursor, bool negated, bool *present);
bool sql_parse_virtual_body(SqlParseCursor *cursor, int *module, void *context,
                            bool (*argument)(void *, int, int));
bool sql_parse_explain(SqlParseCursor *cursor, int *mode);
typedef enum SqlPredicateKind {
    SQL_PREDICATE_BINARY, SQL_PREDICATE_POSTFIX, SQL_PREDICATE_IS,
    SQL_PREDICATE_LIKE, SQL_PREDICATE_BETWEEN, SQL_PREDICATE_IN
} SqlPredicateKind;

typedef struct SqlPredicate {
    SqlPredicateKind kind;
    int op, last;
    bool negated;
} SqlPredicate;

typedef enum SqlPredicatePart {
    SQL_PREDICATE_RHS, SQL_PREDICATE_MIDDLE, SQL_PREDICATE_LIST, SQL_PREDICATE_QUERY
} SqlPredicatePart;

typedef struct SqlPredicateOperand {
    int db, table, last;
} SqlPredicateOperand;

bool sql_parse_predicate_operands(SqlParseCursor *cursor, SqlPredicateKind kind, SqlPredicateOperand *operand,
                                  void *context, bool (*apply)(void *, SqlPredicatePart));
bool sql_parse_predicate(SqlParseCursor *cursor, SqlPredicate *predicate);
typedef enum SqlPrefixPart {
    SQL_PREFIX_EXPR, SQL_PREFIX_LIST, SQL_PREFIX_SELECT, SQL_PREFIX_TYPE
} SqlPrefixPart;

typedef struct SqlPrefixSyntax {
    SqlTokenKind type;
    int op, last;
    bool operand, else_branch;
} SqlPrefixSyntax;

bool sql_parse_structured_prefix(SqlParseCursor *cursor, SqlPrefixSyntax *syntax, void *context,
                                 bool (*apply)(void *, SqlPrefixPart));
typedef enum SqlPrimaryKind {
    SQL_PRIMARY_INVALID, SQL_PRIMARY_UNARY, SQL_PRIMARY_LITERAL, SQL_PRIMARY_VARIABLE,
    SQL_PRIMARY_STRUCTURED, SQL_PRIMARY_FUNCTION, SQL_PRIMARY_QUALIFIED, SQL_PRIMARY_COLUMN
} SqlPrimaryKind;

SqlPrimaryKind sql_parse_primary(const SqlParseCursor *cursor, int *unary_precedence);
bool sql_parse_register(StrView text);
bool sql_parse_register_offset(SqlTokenKind statement_head);

#ifdef __cplusplus
}
#endif

#endif
