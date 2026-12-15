#ifndef MEP_SQL_LSP_SERVER_CORE_H
#define MEP_SQL_LSP_SERVER_CORE_H

#include <stdio.h>

#include "base/map.h"
#include "json.h"
#include "lsp_documents.h"
#include "sql_lex.h"
#include "sql_ast_types.h"
#include "sql_lsp_schema.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct SqlServerState {
    bool running, shutting_down;
    int exit_code;
} SqlServerState;

#define SQL_SERVER_STATE_INIT {true, false, 1}

typedef enum SqlServerMethod {
    SQL_SERVER_UNSUPPORTED,
    SQL_SERVER_INITIALIZE,
    SQL_SERVER_SHUTDOWN,
    SQL_SERVER_EXIT,
    SQL_SERVER_IGNORE,
    SQL_SERVER_SAVE,
    SQL_SERVER_OPEN,
    SQL_SERVER_CHANGE,
    SQL_SERVER_CLOSE,
    SQL_SERVER_COMPLETION,
    SQL_SERVER_HOVER,
    SQL_SERVER_SYMBOLS,
    SQL_SERVER_FOLDS,
    SQL_SERVER_DEFINITION,
    SQL_SERVER_REFERENCES,
    SQL_SERVER_HIGHLIGHTS,
    SQL_SERVER_SIGNATURE,
    SQL_SERVER_PREPARE_RENAME,
    SQL_SERVER_RENAME,
    SQL_SERVER_FORMAT,
    SQL_SERVER_RESOLVE,
} SqlServerMethod;

SqlServerMethod sql_server_dispatch(SqlServerState *state, StrView method, bool request);

typedef struct SqlServerRequest {
    StrView root, uri, opened_text, changed_text, new_name;
    int line, column, indent;
    bool has_change, include_declaration, use_tabs;
} SqlServerRequest;

/* String views borrow the request JSON for the duration of its callback. */
SqlServerRequest sql_server_read_request(const JsonValue *params);

typedef enum SqlServerMode {
    SQL_SERVER_STDIO, SQL_SERVER_LINT, SQL_SERVER_DESCRIBE, SQL_SERVER_CHUNKS,
    SQL_SERVER_TOKENS, SQL_SERVER_HELP, SQL_SERVER_BAD_OPTION,
} SqlServerMode;

typedef struct SqlServerArgs {
    SqlServerMode mode;
    const char *database;
    int missing_operand_status;
} SqlServerArgs;

void sql_server_parse_args(int argc, char *const *argv, SqlServerArgs *args);

void sql_server_database_path(StrView raw, StrView document, StrView home, Str *path);

typedef struct SqlServerDatabaseCache {
    StrMap entries;
} SqlServerDatabaseCache;

typedef SqlSchemaObjects (*SqlServerDatabaseParseFn)(StrView output, StrView path);

typedef struct SqlServerDatabaseResult {
    const SqlSchemaObjects *objects;
    StrView problem;
} SqlServerDatabaseResult;

void sql_server_database_cache_init(SqlServerDatabaseCache *cache);
void sql_server_database_cache_free(SqlServerDatabaseCache *cache);
/* The path view includes all cache-key bytes and points to a NUL-terminated path. */
SqlServerDatabaseResult sql_server_database_load(SqlServerDatabaseCache *cache, StrView key,
                                                 SqlServerDatabaseParseFn parse);

typedef struct SqlServerWorkspace {
    StrMap entries;
} SqlServerWorkspace;

typedef void (*SqlServerWorkspaceVisitFn)(void *context, StrView origin, const SqlSchemaObjects *objects);

void sql_server_workspace_init(SqlServerWorkspace *workspace);
void sql_server_workspace_free(SqlServerWorkspace *workspace);
/* Takes ownership of objects and its contents. */
void sql_server_workspace_put(SqlServerWorkspace *workspace, StrView uri, SqlSchemaObjects objects);
void sql_server_workspace_visit(const SqlServerWorkspace *workspace, StrView exclude,
                                SqlServerWorkspaceVisitFn visit, void *context);

typedef struct SqlServerContext {
    LspDocuments documents;
    SqlServerWorkspace workspace;
} SqlServerContext;

typedef struct SqlServerAnalysis {
    void (*index_document)(SqlServerContext *context, StrView uri, StrView text);
    JsonValue (*diagnostics)(SqlServerContext *context, StrView uri);
    JsonValue (*feature)(SqlServerContext *context, SqlServerMethod action,
                         const SqlServerRequest *request, Str *error);
} SqlServerAnalysis;

int sql_server_serve(const SqlServerAnalysis *analysis);

void sql_server_read_stream(FILE *stream, Str *out);

void sql_server_json_range(JsonValue *value, SqlByteRange range);
JsonValue sql_server_json_hover(StrView markdown, SqlByteRange range);
void sql_server_json_fold(JsonValue *value, int first, int last, StrView kind);
void sql_server_json_location(JsonValue *value, StrView uri, SqlByteRange range);
void sql_server_json_highlight(JsonValue *value, SqlByteRange range, bool write);
void sql_server_json_edit(JsonValue *value, SqlByteRange range, StrView text);
JsonValue sql_server_json_rename_target(SqlByteRange range, StrView placeholder);

typedef struct SqlServerCompletion {
    StrView label, text, detail, documentation;
    int kind;
    SqlByteRange replacement;
} SqlServerCompletion;

typedef struct SqlServerSymbol {
    StrView name, detail;
    int kind, parent;
    SqlByteRange range, selection;
} SqlServerSymbol;

JsonValue sql_server_json_completion_list(void);
void sql_server_json_completion(JsonValue *items, const SqlServerCompletion *item, size_t index);
JsonValue sql_server_json_symbols(const SqlServerSymbol *symbols, size_t count);
JsonValue sql_server_json_signatures(int signature, int parameter);
JsonValue *sql_server_json_signature(JsonValue *items, StrView label, StrView documentation);
void sql_server_json_parameter(JsonValue *items, StrView label);
JsonValue sql_server_json_diagnostics(StrView uri);
void sql_server_json_diagnostic(JsonValue *items, SqlByteRange range, int severity, StrView code, StrView message);

JsonValue sql_server_capabilities(void);

void sql_server_schema_script(StrView output, Str *script);

typedef struct SqlServerChunkError {
    SqlSyntaxLocation location;
    StrView message;
} SqlServerChunkError;

bool sql_server_write_diagnostic(StrView path, SqlByteRange range, int severity, StrView code, StrView message);
void sql_server_write_chunks(const SqlChunks *chunks, const SqlServerChunkError *errors, size_t count);

/* Analysis adapters used by the C executable entry point. */
bool sql_server_lint_file(StrView input, const char *path);
void sql_server_print_chunks(StrView input);
void sql_server_describe(const char *name, const char *database, Str *output);
extern const SqlServerAnalysis sql_server_analysis;

#ifdef __cplusplus
}
#endif

#endif
