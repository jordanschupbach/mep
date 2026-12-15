#ifndef MEP_SQL_FORMAT_CORE_H
#define MEP_SQL_FORMAT_CORE_H

#include "sql_ast_types.h"
#include "sql_lex.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct SqlFormatWriter {
    Str line, output;
    int indent, indent_width;
    bool use_tabs, has_text, has_line, pending_break, blank;
} SqlFormatWriter;

void sql_format_writer_free(SqlFormatWriter *writer);
void sql_format_flush(SqlFormatWriter *writer);
void sql_format_break(SqlFormatWriter *writer, int indent);
void sql_format_pad(SqlFormatWriter *writer, size_t count);
void sql_format_write(SqlFormatWriter *writer, StrView text, bool space);
void sql_format_verbatim(SqlFormatWriter *writer, StrView text);
int sql_format_column(const SqlFormatWriter *writer);

typedef struct SqlFormatToken {
    SqlTokenKind type;
    int line, end_line, width, start;
    bool line_comment, name_like;
} SqlFormatToken;

typedef struct SqlFormatSplit {
    int next, depth, cases, between;
} SqlFormatSplit;

typedef enum SqlFormatClauseKind {
    SQL_CLAUSE_OTHER, SQL_CLAUSE_LIST, SQL_CLAUSE_COND, SQL_CLAUSE_JOIN,
    SQL_CLAUSE_COMPOUND, SQL_CLAUSE_WITH, SQL_CLAUSE_VALUES
} SqlFormatClauseKind;

typedef struct SqlFormatClause {
    int head, body, end;
    SqlFormatClauseKind kind;
} SqlFormatClause;

typedef struct SqlFormatClauseScan {
    int next, depth, cases;
    SqlTokenKind previous;
} SqlFormatClauseScan;

bool sql_format_next_clause(const SqlFormatToken *tokens, SqlFormatClauseScan *scan, int end,
                            SqlFormatClause *clause);
int sql_format_sig(const SqlFormatToken *tokens, int first, int end);
int sql_format_match(const SqlFormatToken *tokens, int first, int end, SqlTokenKind opener, SqlTokenKind closer);
typedef enum SqlFormatSplitKind {
    SQL_SPLIT_COMMA, SQL_SPLIT_LOGICAL, SQL_SPLIT_CASE_ARM
} SqlFormatSplitKind;
int sql_format_split(const SqlFormatToken *tokens, SqlFormatSplit *scan, int end, SqlFormatSplitKind kind);
bool sql_format_forced(const SqlFormatToken *tokens, int first, int end);
bool sql_format_space_at(const SqlFormatToken *tokens, int prev, int current, bool unary);
int sql_format_flat_len(const SqlFormatToken *tokens, int first, int end, int prev, bool unary, bool started);

typedef struct SqlFormatLayout {
    const SqlFormatToken *tokens;
    void *context;
    void (*through)(void *context, int token);
    void (*line_break)(void *context, int indent);
    bool (*fits)(void *context, int first, int end);
    int (*flat_len)(void *context, int first, int end);
    bool (*after_comment)(void *context);
    void (*pad)(void *context, size_t width);
    int (*next_token)(void *context);
    int (*last_on_line)(void *context);
    void (*verbatim)(void *context, int first, int last);
} SqlFormatLayout;

typedef struct SqlFormatTableItem {
    int first, last, name, type_last;
} SqlFormatTableItem;

typedef struct SqlFormatStatement {
    SqlStatementKind kind;
    int first, last, name, module, begin, explain;
    SqlFormatTableItem *items;
    size_t item_count;
    const struct SqlFormatStatement *body;
    size_t body_count;
} SqlFormatStatement;

void sql_format_statement(const SqlFormatLayout *layout, const SqlFormatStatement *statement,
                          int indent, int end);
void sql_format_create_table(const SqlFormatLayout *layout, int name, int end, int indent,
                             SqlFormatTableItem *items, size_t count);
void sql_format_create_view(const SqlFormatLayout *layout, int first, int name, int end, int indent);
void sql_format_query(const SqlFormatLayout *layout, int first, int end, int indent);
void sql_format_expr(const SqlFormatLayout *layout, int first, int end, int indent);
void sql_format_list(const SqlFormatLayout *layout, int first, int end, int indent, bool break_first);

void sql_format_render(Str *out, StrView source, const SqlFormatToken *tokens, size_t token_count,
                       const SqlChunk *chunks, size_t chunk_count,
                       const SqlFormatStatement *statements, size_t statement_count,
                       int indent_width, int width, bool use_tabs, bool upper_keywords);

typedef struct SqlFormatScriptOps {
    void *context;
    bool (*settled)(StrView text);
    bool (*validate)(StrView text, Str *error, int *error_line);
    void (*render)(void *context, StrView text, int indent_width, int width, Str *out);
} SqlFormatScriptOps;

bool sql_format_script(StrView text, int indent_width, int width, const SqlFormatScriptOps *ops,
                       Str *out, Str *error, int *error_line);

int sql_format_mismatch(StrView original, StrView formatted);
bool sql_format_operand(SqlTokenKind type);
bool sql_format_call_paren(SqlTokenKind name, bool name_like, SqlTokenKind before);
bool sql_format_space(SqlTokenKind previous, SqlTokenKind current, bool unary, bool call_paren);

#ifdef __cplusplus
}
#endif

#endif
