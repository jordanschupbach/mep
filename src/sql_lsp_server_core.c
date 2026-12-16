#include "sql_lsp_server_core.h"

#include "base/array.h"
#include "lsp_uri.h"
#include "rpc_json.h"
#include "rpc_stdio.h"
#include "sql_lsp_index_core.h"

#include <limits.h>
#include <stdio.h>

#ifndef _WIN32
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

SqlServerMethod sql_server_dispatch(SqlServerState *state, StrView method, bool request) {
    static const struct {
        const char *name;
        SqlServerMethod method;
        bool request_only;
    } methods[] = {
        {"initialize", SQL_SERVER_INITIALIZE, false},
        {"shutdown", SQL_SERVER_SHUTDOWN, false},
        {"exit", SQL_SERVER_EXIT, false},
        {"initialized", SQL_SERVER_IGNORE, false},
        {"workspace/didChangeConfiguration", SQL_SERVER_IGNORE, false},
        {"$/setTrace", SQL_SERVER_IGNORE, false},
        {"textDocument/didSave", SQL_SERVER_SAVE, false},
        {"textDocument/didOpen", SQL_SERVER_OPEN, false},
        {"textDocument/didChange", SQL_SERVER_CHANGE, false},
        {"textDocument/didClose", SQL_SERVER_CLOSE, false},
        {"textDocument/completion", SQL_SERVER_COMPLETION, true},
        {"textDocument/hover", SQL_SERVER_HOVER, true},
        {"textDocument/documentSymbol", SQL_SERVER_SYMBOLS, true},
        {"textDocument/foldingRange", SQL_SERVER_FOLDS, true},
        {"textDocument/definition", SQL_SERVER_DEFINITION, true},
        {"textDocument/references", SQL_SERVER_REFERENCES, true},
        {"textDocument/documentHighlight", SQL_SERVER_HIGHLIGHTS, true},
        {"textDocument/signatureHelp", SQL_SERVER_SIGNATURE, true},
        {"textDocument/prepareRename", SQL_SERVER_PREPARE_RENAME, true},
        {"textDocument/rename", SQL_SERVER_RENAME, true},
        {"textDocument/formatting", SQL_SERVER_FORMAT, true},
        {"textDocument/rangeFormatting", SQL_SERVER_FORMAT, true},
        {"completionItem/resolve", SQL_SERVER_RESOLVE, true},
    };
    for (size_t i = 0; i < sizeof(methods) / sizeof(methods[0]); ++i) {
        if (!sv_eq_cstr(method, methods[i].name)) continue;
        const SqlServerMethod action = methods[i].method;
        if (action == SQL_SERVER_SHUTDOWN) state->shutting_down = true;
        if (action == SQL_SERVER_EXIT) {
            state->exit_code = state->shutting_down ? 0 : 1;
            state->running = false;
        }
        if (!request && methods[i].request_only) return SQL_SERVER_IGNORE;
        return action;
    }
    return request ? SQL_SERVER_UNSUPPORTED : SQL_SERVER_IGNORE;
}

static const JsonValue *request_field(const JsonValue *object, StrView name) {
    return object ? json_object_get(object, name) : NULL;
}

static StrView request_string(const JsonValue *object, StrView name) {
    const JsonValue *value = request_field(object, name);
    return value && value->type == JSON_STRING ? str_view(&value->string) : SV_LIT("");
}

static int request_integer(const JsonValue *object, StrView name, int fallback) {
    const JsonValue *value = request_field(object, name);
    if (!value || value->type != JSON_NUMBER ||
        !(value->number > (double)INT_MIN - 1 && value->number < (double)INT_MAX + 1)) return fallback;
    return (int)value->number;
}

SqlServerRequest sql_server_read_request(const JsonValue *params) {
    SqlServerRequest request = {0};
    const JsonValue *document = request_field(params, SV_LIT("textDocument"));
    const JsonValue *changes = request_field(params, SV_LIT("contentChanges"));
    const JsonValue *position = request_field(params, SV_LIT("position"));
    const JsonValue *context = request_field(params, SV_LIT("context"));
    const JsonValue *declaration = request_field(context, SV_LIT("includeDeclaration"));
    const JsonValue *options = request_field(params, SV_LIT("options"));
    const JsonValue *spaces = request_field(options, SV_LIT("insertSpaces"));
    request.root = request_string(params, SV_LIT("rootUri"));
    if (!request.root.len) request.root = request_string(params, SV_LIT("rootPath"));
    request.uri = request_string(document, SV_LIT("uri"));
    request.opened_text = request_string(document, SV_LIT("text"));
    request.has_change = changes && changes->type == JSON_ARRAY && changes->len;
    if (request.has_change) request.changed_text = request_string(&changes->items[changes->len - 1], SV_LIT("text"));
    request.new_name = request_string(params, SV_LIT("newName"));
    request.line = request_integer(position, SV_LIT("line"), 0);
    request.column = request_integer(position, SV_LIT("character"), 0);
    request.indent = request_integer(options, SV_LIT("tabSize"), 4);
    if (request.indent <= 0 || request.indent > 16) request.indent = 4;
    request.include_declaration = !context || (declaration && declaration->type == JSON_BOOL && declaration->boolean);
    request.use_tabs = spaces && spaces->type == JSON_BOOL && !spaces->boolean;
    return request;
}

static void index_workspace(StrView root, const SqlServerAnalysis *analysis, SqlServerContext *context);

typedef struct SqlServerSession {
    SqlServerState state;
    SqlServerContext context;
    const SqlServerAnalysis *analysis;
} SqlServerSession;

static void publish_diagnostics(SqlServerSession *session, StrView uri) {
    rpc_json_notify(SV_LIT("textDocument/publishDiagnostics"),
                    session->analysis->diagnostics(&session->context, uri));
}

static void handle_request(void *context, StrView method, const JsonValue *id, const JsonValue *parameters) {
    SqlServerSession *session = context;
    const SqlServerMethod action = sql_server_dispatch(&session->state, method, id != NULL);
    const SqlServerRequest request = sql_server_read_request(parameters);
    switch (action) {
    case SQL_SERVER_INITIALIZE:
        rpc_json_reply(id, sql_server_capabilities());
        if (request.root.len) {
            Str root = lsp_uri_to_path(request.root);
            index_workspace(str_view(&root), session->analysis, &session->context);
            str_free(&root);
        }
        return;
    case SQL_SERVER_SHUTDOWN:
        rpc_json_reply(id, (JsonValue){0});
        return;
    case SQL_SERVER_SAVE: {
        const StrList *lines = lsp_documents_get(&session->context.documents, request.uri);
        Str text = lines ? strlist_join(lines, SV_LIT("\n")) : (Str)STR_INIT;
        session->analysis->index_document(&session->context, request.uri, str_view(&text));
        str_free(&text);
        publish_diagnostics(session, request.uri);
        return;
    }
    case SQL_SERVER_OPEN:
        lsp_documents_set(&session->context.documents, request.uri, request.opened_text);
        publish_diagnostics(session, request.uri);
        return;
    case SQL_SERVER_CHANGE:
        if (request.has_change) lsp_documents_set(&session->context.documents, request.uri, request.changed_text);
        publish_diagnostics(session, request.uri);
        return;
    case SQL_SERVER_CLOSE:
        lsp_documents_remove(&session->context.documents, request.uri);
        rpc_json_notify(SV_LIT("textDocument/publishDiagnostics"), sql_server_json_diagnostics(request.uri));
        return;
    case SQL_SERVER_RESOLVE: {
        JsonValue result = {0};
        if (parameters) json_copy(&result, parameters);
        rpc_json_reply(id, result);
        return;
    }
    case SQL_SERVER_UNSUPPORTED: {
        Str error = str_from(SV_LIT("Unsupported method: "));
        str_append(&error, method);
        rpc_json_reply_error(id, -32601, str_view(&error));
        str_free(&error);
        return;
    }
    case SQL_SERVER_IGNORE:
    case SQL_SERVER_EXIT:
        return;
    default:
        break;
    }

    Str error = STR_INIT;
    JsonValue result = session->analysis->feature(&session->context, action, &request, &error);
    if (error.len) {
        json_free(&result);
        rpc_json_reply_error(id, -32803, str_view(&error));
    } else {
        rpc_json_reply(id, result);
    }
    str_free(&error);
}

static bool session_running(void *context) {
    const SqlServerSession *session = context;
    return session->state.running;
}

static void receive_message(void *context, StrView body) {
    rpc_json_receive(body, context, handle_request);
}

int sql_server_serve(const SqlServerAnalysis *analysis) {
    SqlServerSession session = {.state = SQL_SERVER_STATE_INIT, .analysis = analysis};
    lsp_documents_init(&session.context.documents);
    sql_server_workspace_init(&session.context.workspace);
    sql_server_database_cache_init(&session.context.cache);
    rpc_stdio_run(&session, session_running, receive_message);
    sql_server_workspace_free(&session.context.workspace);
    sql_server_database_cache_free(&session.context.cache);
    lsp_documents_free(&session.context.documents);
    return session.state.exit_code;
}

void sql_server_parse_args(int argc, char *const *argv, SqlServerArgs *args) {
    *args = (SqlServerArgs){.mode = SQL_SERVER_STDIO, .database = ""};
    if (argc < 2) return;

    static const struct {
        const char *name;
        SqlServerMode mode;
    } options[] = {
        {"--stdio", SQL_SERVER_STDIO},
        {"--lint", SQL_SERVER_LINT},
        {"--describe", SQL_SERVER_DESCRIBE},
        {"--chunks", SQL_SERVER_CHUNKS},
        {"--tokens", SQL_SERVER_TOKENS},
        {"--help", SQL_SERVER_HELP},
        {"-h", SQL_SERVER_HELP},
    };
    const StrView option = sv_from_cstr(argv[1]);
    args->mode = SQL_SERVER_BAD_OPTION;
    for (size_t i = 0; i < sizeof(options) / sizeof(options[0]); ++i) {
        if (!sv_eq_cstr(option, options[i].name)) continue;
        args->mode = options[i].mode;
        break;
    }

    if (args->mode == SQL_SERVER_DESCRIBE) {
        if (argc < 3) args->missing_operand_status = 1;
        for (int i = 3; i < argc - 1; ++i) {
            if (sv_eq_cstr(sv_from_cstr(argv[i]), "--database")) args->database = argv[i + 1];
        }
    } else if (args->mode == SQL_SERVER_TOKENS && argc < 3) {
        args->missing_operand_status = 2;
    }
}

void sql_server_database_path(StrView raw, StrView document, StrView home, Str *path) {
    if (raw.len >= 2 && (raw.ptr[0] == '"' || raw.ptr[0] == '\'') &&
        raw.ptr[0] == raw.ptr[raw.len - 1]) {
        raw = sv_sub(raw, 1, raw.len - 2);
    }
    Str expanded = STR_INIT;
    if (raw.len && raw.ptr[0] == '~' && (raw.len == 1 || raw.ptr[1] == '/')) {
        str_append(&expanded, home);
        str_append(&expanded, sv_sub(raw, 1, raw.len - 1));
        raw = str_view(&expanded);
    }
    if (raw.len && raw.ptr[0] != '/' && document.len) {
        const size_t slash = sv_rfind_char(document, '/');
        const StrView directory = slash == SV_NPOS ? SV_LIT(".") : sv_sub(document, 0, slash ? slash : 1);
        str_append(path, directory);
        str_push(path, '/');
    }
    str_append(path, raw);
    str_free(&expanded);
}

typedef struct DatabaseEntry {
    long long mtime, size;
    SqlSchemaObjects objects;
    Str problem;
} DatabaseEntry;

void sql_server_database_cache_init(SqlServerDatabaseCache *cache) {
    strmap_init(&cache->entries, sizeof(DatabaseEntry));
}

#ifndef _WIN32
static void database_entry_clear(DatabaseEntry *entry) {
    sql_schema_objects_free(&entry->objects);
    str_clear(&entry->problem);
}

#endif

void sql_server_database_cache_free(SqlServerDatabaseCache *cache) {
    for (size_t i = 0; i < strmap_len(&cache->entries); ++i) {
        DatabaseEntry *entry = strmap_value_at(&cache->entries, i);
        sql_schema_objects_free(&entry->objects);
        str_free(&entry->problem);
    }
    strmap_free(&cache->entries);
}

#ifndef _WIN32
static int capture_schema(const char *path, Str *output);
#endif

SqlServerDatabaseResult sql_server_database_load(SqlServerDatabaseCache *cache, StrView key,
                                                 SqlServerDatabaseParseFn parse) {
    bool added;
    DatabaseEntry *entry = strmap_put(&cache->entries, key, &added);
    if (added) entry->mtime = entry->size = -1;
#ifdef _WIN32
    (void)parse;
    return (SqlServerDatabaseResult){NULL, SV_LIT("reading a database schema is not supported on this platform")};
#else
    struct stat st;
    if (stat(key.ptr, &st) != 0) {
        database_entry_clear(entry);
        entry->mtime = entry->size = -1;
        str_append_cstr(&entry->problem, "database ");
        str_append(&entry->problem, key);
        str_append_cstr(&entry->problem, " does not exist");
    } else if (entry->mtime != (long long)st.st_mtime || entry->size != (long long)st.st_size) {
        database_entry_clear(entry);
        entry->mtime = (long long)st.st_mtime;
        entry->size = (long long)st.st_size;
        Str output = STR_INIT;
        const int status = capture_schema(key.ptr, &output);
        if (status == 0) {
            entry->objects = parse(str_view(&output), key);
        } else if (status == 127 || status < 0) {
            str_append_cstr(&entry->problem, "sqlite3 is not on PATH, so the schema of ");
            str_append(&entry->problem, key);
            str_append_cstr(&entry->problem, " cannot be read");
            entry->mtime = -1;
        } else {
            str_append_cstr(&entry->problem, "sqlite3 could not read ");
            str_append(&entry->problem, key);
            str_append_cstr(&entry->problem, " as a database");
        }
        str_free(&output);
    }
    return (SqlServerDatabaseResult){&entry->objects, str_view(&entry->problem)};
#endif
}

void sql_server_workspace_init(SqlServerWorkspace *workspace) {
    strmap_init(&workspace->entries, sizeof(SqlSchemaObjects));
}

void sql_server_workspace_free(SqlServerWorkspace *workspace) {
    for (size_t i = 0; i < strmap_len(&workspace->entries); ++i)
        sql_schema_objects_free(strmap_value_at(&workspace->entries, i));
    strmap_free(&workspace->entries);
}

void sql_server_workspace_put(SqlServerWorkspace *workspace, StrView uri, SqlSchemaObjects objects) {
    SqlSchemaObjects *slot = strmap_put(&workspace->entries, uri, NULL);
    sql_schema_objects_free(slot);
    *slot = objects;
}

void sql_server_workspace_visit(const SqlServerWorkspace *workspace, StrView exclude,
                                SqlServerWorkspaceVisitFn visit, void *context) {
    const size_t count = strmap_len(&workspace->entries);
    if (!count) return;
    size_t *order = strmap_sorted_order(&workspace->entries);
    for (size_t i = 0; i < count; ++i) {
        const StrView uri = strmap_key_at(&workspace->entries, order[i]);
        if (sv_eq(uri, exclude)) continue;
        Str path = lsp_uri_to_path(uri);
        const StrView decoded = str_view(&path);
        const size_t slash = sv_rfind_char(decoded, '/');
        const StrView origin = slash == SV_NPOS ? decoded : sv_tail(decoded, slash + 1);
        const SqlSchemaObjects *objects = strmap_value_at(&workspace->entries, order[i]);
        visit(context, origin, objects);
        str_free(&path);
    }
    free(order);
}

void sql_server_read_stream(FILE *stream, Str *out) {
    char bytes[8192];
    size_t count;
    while ((count = fread(bytes, 1, sizeof(bytes), stream)) != 0) str_append_n(out, bytes, count);
}

static void index_workspace(StrView root, const SqlServerAnalysis *analysis, SqlServerContext *context) {
#ifdef _WIN32
    (void)root;
    (void)analysis;
    (void)context;
#else
    ARRAY(Str) directories = {0};
    array_push(&directories, str_from(root));
    Str path = STR_INIT, uri = STR_INIT, text = STR_INIT;
    size_t budget = 20000;
    while (directories.len && budget) {
        Str directory = array_pop(&directories);
        DIR *dir = opendir(str_cstr(&directory));
        if (dir) {
            struct dirent *entry;
            while ((entry = readdir(dir)) != NULL) {
                const StrView name = sv_from_cstr(entry->d_name);
                if (!name.len || name.ptr[0] == '.' || sv_eq_cstr(name, "node_modules") ||
                    sv_eq_cstr(name, "target") || sv_eq_cstr(name, "out") || sv_eq_cstr(name, "build"))
                    continue;
                str_clear(&path);
                str_append(&path, str_view(&directory));
                str_push(&path, '/');
                str_append(&path, name);
                struct stat st;
                if (stat(str_cstr(&path), &st) != 0) continue;
                if (S_ISDIR(st.st_mode)) {
                    array_push(&directories, str_from(str_view(&path)));
                    continue;
                }
                if (st.st_size > 2 * 1024 * 1024 || !budget) continue;
                if (!sv_ends_with(name, SV_LIT(".sql")) && !sv_ends_with(name, SV_LIT(".SQL"))) continue;
                --budget;
                FILE *file = fopen(str_cstr(&path), "rb");
                if (!file) continue;
                str_clear(&text);
                sql_server_read_stream(file, &text);
                fclose(file);
                str_clear(&uri);
                str_append_cstr(&uri, "file://");
                str_append(&uri, str_view(&path));
                analysis->index_document(context, str_view(&uri), str_view(&text));
            }
            closedir(dir);
        }
        str_free(&directory);
    }
    for (size_t i = 0; i < directories.len; ++i) str_free(&directories.items[i]);
    array_free(&directories);
    str_free(&path);
    str_free(&uri);
    str_free(&text);
#endif
}

static void json_position(JsonValue *value, int line, int column) {
    json_set_number(json_object_set(value, SV_LIT("line")), line);
    json_set_number(json_object_set(value, SV_LIT("character")), column);
}

void sql_server_json_range(JsonValue *value, SqlByteRange range) {
    json_position(json_object_set(value, SV_LIT("start")), range.line, range.col);
    json_position(json_object_set(value, SV_LIT("end")), range.end_line, range.end_col);
}

JsonValue sql_server_json_hover(StrView markdown, SqlByteRange range) {
    JsonValue result = {0};
    JsonValue *contents = json_object_set(&result, SV_LIT("contents"));
    json_set_string(json_object_set(contents, SV_LIT("kind")), SV_LIT("markdown"));
    json_set_string(json_object_set(contents, SV_LIT("value")), markdown);
    sql_server_json_range(json_object_set(&result, SV_LIT("range")), range);
    return result;
}

void sql_server_json_fold(JsonValue *value, int first, int last, StrView kind) {
    json_set_number(json_object_set(value, SV_LIT("startLine")), first);
    json_set_number(json_object_set(value, SV_LIT("endLine")), last);
    if (kind.len) json_set_string(json_object_set(value, SV_LIT("kind")), kind);
}

void sql_server_json_location(JsonValue *value, StrView uri, SqlByteRange range) {
    json_set_string(json_object_set(value, SV_LIT("uri")), uri);
    sql_server_json_range(json_object_set(value, SV_LIT("range")), range);
}

void sql_server_json_highlight(JsonValue *value, SqlByteRange range, bool write) {
    sql_server_json_range(json_object_set(value, SV_LIT("range")), range);
    json_set_number(json_object_set(value, SV_LIT("kind")), write ? 3 : 2);
}

void sql_server_json_edit(JsonValue *value, SqlByteRange range, StrView text) {
    sql_server_json_range(json_object_set(value, SV_LIT("range")), range);
    json_set_string(json_object_set(value, SV_LIT("newText")), text);
}

JsonValue sql_server_json_rename_target(SqlByteRange range, StrView placeholder) {
    JsonValue result = {0};
    sql_server_json_range(json_object_set(&result, SV_LIT("range")), range);
    json_set_string(json_object_set(&result, SV_LIT("placeholder")), placeholder);
    return result;
}

JsonValue sql_server_json_completion_list(void) {
    JsonValue result = {0};
    json_set_bool(json_object_set(&result, SV_LIT("isIncomplete")), false);
    json_set_array(json_object_set(&result, SV_LIT("items")));
    return result;
}

void sql_server_json_completion(JsonValue *items, const SqlServerCompletion *item, size_t index) {
    JsonValue *value = json_array_push(items);
    json_set_string(json_object_set(value, SV_LIT("label")), item->label);
    json_set_number(json_object_set(value, SV_LIT("kind")), item->kind);
    json_set_string(json_object_set(value, SV_LIT("insertText")), item->text);
    json_set_number(json_object_set(value, SV_LIT("insertTextFormat")), 1);
    if (item->detail.len) json_set_string(json_object_set(value, SV_LIT("detail")), item->detail);
    if (item->documentation.len)
        json_set_string(json_object_set(value, SV_LIT("documentation")), item->documentation);
    Str order = STR_INIT;
    str_appendf(&order, "%04zu", index);
    json_set_string(json_object_set(value, SV_LIT("sortText")), str_view(&order));
    str_free(&order);
    sql_server_json_edit(json_object_set(value, SV_LIT("textEdit")), item->replacement, item->text);
}

JsonValue sql_server_json_symbols(const SqlServerSymbol *symbols, size_t count) {
    ARRAY(JsonValue) nodes = {0};
    for (size_t i = 0; i < count; ++i) array_push(&nodes, (JsonValue){0});
    for (size_t i = count; i-- > 0;) {
        const SqlServerSymbol *symbol = &symbols[i];
        JsonValue value = {0};
        json_set_string(json_object_set(&value, SV_LIT("name")), symbol->name);
        if (symbol->detail.len)
            json_set_string(json_object_set(&value, SV_LIT("detail")), symbol->detail);
        json_set_number(json_object_set(&value, SV_LIT("kind")), symbol->kind);
        sql_server_json_range(json_object_set(&value, SV_LIT("range")), symbol->range);
        sql_server_json_range(json_object_set(&value, SV_LIT("selectionRange")), symbol->selection);
        if (nodes.items[i].type != JSON_NULL)
            json_object_append(&value, SV_LIT("children"), &nodes.items[i]);
        if (symbol->parent >= 0 && (size_t)symbol->parent < count)
            *json_array_push(&nodes.items[symbol->parent]) = value;
        else
            nodes.items[i] = value;
    }
    JsonValue result = {0};
    json_set_array(&result);
    for (size_t i = 0; i < count; ++i) {
        if (symbols[i].parent < 0 && nodes.items[i].type == JSON_OBJECT)
            *json_array_push(&result) = nodes.items[i];
        else
            json_free(&nodes.items[i]);
    }
    array_free(&nodes);
    return result;
}

JsonValue sql_server_json_signatures(int signature, int parameter) {
    JsonValue result = {0};
    json_set_array(json_object_set(&result, SV_LIT("signatures")));
    json_set_number(json_object_set(&result, SV_LIT("activeSignature")), signature);
    json_set_number(json_object_set(&result, SV_LIT("activeParameter")), parameter);
    return result;
}

JsonValue *sql_server_json_signature(JsonValue *items, StrView label, StrView documentation) {
    JsonValue *value = json_array_push(items);
    json_set_string(json_object_set(value, SV_LIT("label")), label);
    if (documentation.len) json_set_string(json_object_set(value, SV_LIT("documentation")), documentation);
    JsonValue *parameters = json_object_set(value, SV_LIT("parameters"));
    json_set_array(parameters);
    return parameters;
}

void sql_server_json_parameter(JsonValue *items, StrView label) {
    json_set_string(json_object_set(json_array_push(items), SV_LIT("label")), label);
}

JsonValue sql_server_json_diagnostics(StrView uri) {
    JsonValue result = {0};
    json_set_string(json_object_set(&result, SV_LIT("uri")), uri);
    json_set_array(json_object_set(&result, SV_LIT("diagnostics")));
    return result;
}

void sql_server_json_diagnostic(JsonValue *items, SqlByteRange range, int severity, StrView code, StrView message) {
    JsonValue *value = json_array_push(items);
    sql_server_json_range(json_object_set(value, SV_LIT("range")), range);
    json_set_number(json_object_set(value, SV_LIT("severity")), severity);
    json_set_string(json_object_set(value, SV_LIT("code")), code);
    json_set_string(json_object_set(value, SV_LIT("source")), SV_LIT("sql"));
    json_set_string(json_object_set(value, SV_LIT("message")), message);
}

JsonValue sql_server_capabilities(void) {
    JsonValue result = {0};
    JsonValue *caps = json_object_set(&result, SV_LIT("capabilities"));
    json_set_string(json_object_set(caps, SV_LIT("positionEncoding")), SV_LIT("utf-8"));

    JsonValue *sync = json_object_set(caps, SV_LIT("textDocumentSync"));
    json_set_bool(json_object_set(sync, SV_LIT("openClose")), true);
    json_set_number(json_object_set(sync, SV_LIT("change")), 1);
    json_set_bool(json_object_set(sync, SV_LIT("save")), true);

    JsonValue *completion = json_object_set(caps, SV_LIT("completionProvider"));
    json_set_bool(json_object_set(completion, SV_LIT("resolveProvider")), false);
    JsonValue *triggers = json_object_set(completion, SV_LIT("triggerCharacters"));
    json_set_string(json_array_push(triggers), SV_LIT("."));

    JsonValue *signature = json_object_set(caps, SV_LIT("signatureHelpProvider"));
    triggers = json_object_set(signature, SV_LIT("triggerCharacters"));
    json_set_string(json_array_push(triggers), SV_LIT("("));
    json_set_string(json_array_push(triggers), SV_LIT(","));

    static const char *const providers[] = {
        "hoverProvider", "documentSymbolProvider", "foldingRangeProvider", "definitionProvider",
        "referencesProvider", "documentHighlightProvider",
    };
    for (size_t i = 0; i < sizeof(providers) / sizeof(providers[0]); ++i)
        json_set_bool(json_object_set(caps, sv_from_cstr(providers[i])), true);

    JsonValue *rename = json_object_set(caps, SV_LIT("renameProvider"));
    json_set_bool(json_object_set(rename, SV_LIT("prepareProvider")), true);
    json_set_bool(json_object_set(caps, SV_LIT("documentFormattingProvider")), true);
    json_set_bool(json_object_set(caps, SV_LIT("documentRangeFormattingProvider")), true);

    JsonValue *info = json_object_set(&result, SV_LIT("serverInfo"));
    json_set_string(json_object_set(info, SV_LIT("name")), SV_LIT("mep-sql-lsp"));
    json_set_string(json_object_set(info, SV_LIT("version")), SV_LIT("1"));
    return result;
}

void sql_server_schema_script(StrView output, Str *script) {
    JsonValue rows = {0};
    if (!json_parse(output, &rows)) return;
    if (rows.type == JSON_ARRAY) {
        for (size_t i = 0; i < rows.len; ++i)
            sql_index_append_schema_sql(script, request_string(&rows.items[i], SV_LIT("sql")));
    }
    json_free(&rows);
}

#ifndef _WIN32
static int capture_schema(const char *path, Str *output) {
    char *const args[] = {
        "sqlite3", "-readonly", "-batch", "-json", (char *)path,
        "SELECT type, name, tbl_name, sql FROM sqlite_schema", NULL,
    };
    int out[2];
    if (pipe(out) != 0) return -1;
    const pid_t pid = fork();
    if (pid < 0) {
        close(out[0]);
        close(out[1]);
        return -1;
    }
    if (pid == 0) {
        close(out[0]);
        if (dup2(out[1], STDOUT_FILENO) < 0) _exit(127);
        if (out[1] != STDOUT_FILENO) close(out[1]);
        const int devnull = open("/dev/null", O_RDWR);
        if (devnull >= 0) {
            dup2(devnull, STDIN_FILENO);
            dup2(devnull, STDERR_FILENO);
            if (devnull > STDERR_FILENO) close(devnull);
        }
        execvp(args[0], args);
        _exit(127);
    }
    close(out[1]);
    char buf[8192];
    for (;;) {
        const ssize_t n = read(out[0], buf, sizeof(buf));
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        str_append_n(output, buf, (size_t)n);
    }
    close(out[0]);
    int status;
    pid_t waited;
    do {
        waited = waitpid(pid, &status, 0);
    } while (waited < 0 && errno == EINTR);
    return waited == pid && WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}
#endif


bool sql_server_write_diagnostic(StrView path, SqlByteRange range, int severity, StrView code, StrView message) {
    Str line = STR_INIT;
    sql_index_format_diagnostic(&line, path, range, severity, code, message);
    puts(str_cstr(&line));
    str_free(&line);
    return sql_index_diagnostic_fails(severity);
}

void sql_server_write_chunks(const SqlChunks *chunks, const SqlServerChunkError *errors, size_t count) {
    ARRAY(const SqlServerChunkError *) first = {0};
    for (size_t i = 0; i < chunks->len; ++i) array_push(&first, NULL);
    for (size_t i = 0; i < count; ++i) {
        const int chunk = errors[i].location.chunk;
        if (chunk >= 0 && (size_t)chunk < first.len && !first.items[chunk])
            first.items[chunk] = &errors[i];
    }
    for (size_t i = 0; i < chunks->len; ++i) {
        const SqlChunk chunk = chunks->items[i];
        const SqlServerChunkError *error = first.items[i];
        if (!error) {
            printf("%d\t%d\tok\t-1\t\n", chunk.start, chunk.end);
            continue;
        }
        const int offset = error->location.offset;
        printf("%d\t%d\t%s\t%d\t", chunk.start, chunk.end, error->location.syntax ? "syntax" : "action",
               offset < 0 ? -1 : offset - chunk.start);
        for (size_t j = 0; j < error->message.len && error->message.ptr[j]; ++j) {
            const unsigned char ch = (unsigned char)error->message.ptr[j];
            if (ch == '\n') fputs("\\n", stdout);
            else putchar(ch);
        }
        putchar('\n');
    }
    array_free(&first);
}
