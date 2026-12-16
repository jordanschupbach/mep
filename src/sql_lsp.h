#ifndef MEP_SQL_LSP_H
#define MEP_SQL_LSP_H
#include "sql_lsp_index.h"
#include "sql_lsp_server_core.h"

// A request borrows the source and schema. The semantic index is built on
// first use. Feature results borrow the request until sql_request_free.
typedef struct {
    Arena arena;
    StrView text;
    IndexedStrings lines;
    SqlLspContext ctx;
    SqlIndex index;
    bool indexed;
} SqlRequest;
typedef struct {
    SqlRequest *doc;
    int line, col;
} SqlQuery;
typedef ARRAY(SqlServerCompletion) SqlCompletions;
typedef ARRAY(SqlServerSymbol) SqlSymbols;
typedef struct {
    bool found;
    SqlByteRange range;
    StrView text;
} SqlHover;
typedef struct {
    StrView uri;
    SqlByteRange range;
} SqlLocation;
typedef ARRAY(SqlLocation) SqlLocations;
typedef struct {
    SqlByteRange range;
    bool is_definition, is_write;
} SqlReference;
typedef ARRAY(SqlReference) SqlReferences;
typedef struct {
    SqlByteRange range;
    StrView new_text;
} SqlEdit;
typedef ARRAY(SqlEdit) SqlEdits;
typedef struct {
    bool found;
    SqlByteRange range;
    StrView placeholder;
} SqlRenameTarget;
typedef struct {
    StrView label;
    IndexedStrings params;
} SqlSignature;
typedef struct {
    bool found;
    ARRAY(SqlSignature) signatures;
    StrView documentation;
    int active_signature, active_param;
} SqlSignatures;
void sql_request_init(SqlRequest *d, StrView text);
void sql_request_free(SqlRequest *d);
SqlIndex *sql_request_index(SqlRequest *d);
SqlLspDiagnostics sql_diagnostics(SqlRequest *d);
SqlCompletions sql_completions(SqlQuery q);
SqlHover sql_hover(SqlQuery q);
SqlLocations sql_definition(SqlQuery q);
SqlReferences sql_references(SqlQuery q);
SqlRenameTarget sql_prepare_rename(SqlQuery q);
SqlEdits sql_rename(SqlQuery q, StrView name, Str *error);
SqlEdits sql_format_edits(SqlRequest *d, int indent, bool tabs, Str *error);
SqlSignatures sql_signature(SqlQuery q);
SqlSymbols sql_symbols(SqlRequest *d);
SqlFoldRanges sql_folds(SqlRequest *d);
StrView sql_quote(Arena *a, StrView name);
StrView sql_dequoted(Arena *a, StrView name);
StrView sql_columns_block(Arena *a, const SqlLspObject *o);
const char *sql_kind_name(SqlSchemaObjectKind kind);
SqlLspObjects sql_all_objects(SqlRequest *d);
int sql_offset(const SqlIndex *x, int line, int col);
void sql_describe(Str *out, StrView name, SqlLspObjects objects);
#endif
