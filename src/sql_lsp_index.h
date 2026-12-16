#ifndef MEP_SQL_LSP_INDEX_H
#define MEP_SQL_LSP_INDEX_H
#include "sql_parse.h"
#include "sql_lsp_index_core.h"
#include "indexed_lsp_text.h"

// Views borrow the workspace schema or the index arena. The server stores
// persistent copies in SqlSchemaObjects when a document enters the cache.
typedef struct {
    SqlSchemaColumnFields fields;
    StrView name, type, uri;
} SqlLspColumn;
typedef ARRAY(SqlLspColumn) SqlLspColumns;
typedef struct {
    SqlSchemaObjectFields fields;
    StrView name, table, module, sql, origin, uri;
    SqlLspColumns columns;
} SqlLspObject;
typedef ARRAY(SqlLspObject) SqlLspObjects;
typedef struct {
    SqlLspObjects workspace, database;
    bool database_loaded;
    StrView database_path, database_problem;
} SqlLspContext;
typedef struct {
    SqlByteRange range;
    int severity;
    StrView code, message;
} SqlLspDiagnostic;
typedef ARRAY(SqlLspDiagnostic) SqlLspDiagnostics;
typedef struct {
    SqlIdxTargetKind kind;
    int column, decl_tok;
    bool local;
    StrView key, name, type, table;
    const SqlLspObject *object;
    IndexedStrings columns;
} SqlIdxTarget;
typedef ARRAY(SqlIdxTarget) SqlTargets;
typedef struct {
    SqlParse parse;
    SqlLineStarts lines;
    SqlLspObjects local;
    SqlTargets targets;
    SqlIdxOccurrences occs;
    SqlIdxCalls calls;
    SqlLspDiagnostics diags;
} SqlIndex;
SqlByteRange sql_range_of(const SqlIndex *x, int token);
SqlSchemaResultName sql_result_name(const SqlParse *p, const SqlResultCol *c);
SqlLspObjects sql_objects_of(SqlIndex *x, StrView origin, StrView uri);
SqlSchemaObjects sql_script_objects(StrView text, StrView origin, StrView uri, bool database);
void sql_append_objects(Arena *a, SqlLspObjects *out, const SqlSchemaObjects *objects, const StrView *origin);
void sql_build_index(SqlIndex *x, StrView text, const SqlLspContext *ctx);
void sql_free_index(SqlIndex *x);
#endif
