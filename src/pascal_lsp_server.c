// Pascal stdio language server. All request positions are UTF-8 byte columns.
#include "pascal_lsp_cli.h"

#include <limits.h>

#include "base/mem.h"
#include "lsp_uri.h"
#include "rpc_json.h"
#include "rpc_stdio.h"

typedef struct Server {
    PascalWorkspace workspace;
    StrMap documents;
    bool running, shutting_down;
    int exit_code;
} Server;

static const JsonValue *member(const JsonValue *value, const char *key) {
    return value ? json_object_get(value, sv_from_cstr(key)) : NULL;
}

static StrView string_value(const JsonValue *value) {
    return value && value->type == JSON_STRING ? str_view(&value->string) : SV_LIT("");
}

static int int_value(const JsonValue *value) {
    if (!value || value->type != JSON_NUMBER) return 0;
    return value->number > (double)INT_MIN - 1 && value->number < (double)INT_MAX + 1 ? (int)value->number : INT_MIN;
}

static void text(JsonValue *value, const char *key, StrView content) {
    json_set_string(json_object_set(value, sv_from_cstr(key)), content);
}

static void number(JsonValue *value, const char *key, int n) {
    json_set_number(json_object_set(value, sv_from_cstr(key)), n);
}

static void put(JsonValue *value, const char *key, JsonValue content) {
    *json_object_set(value, sv_from_cstr(key)) = content;
}

static JsonValue array(void) {
    JsonValue value = {0};
    json_set_array(&value);
    return value;
}

static JsonValue position(int line, int col) {
    JsonValue value = {0};
    number(&value, "line", line);
    number(&value, "character", col);
    return value;
}

static JsonValue range(PascalLspRange selection) {
    JsonValue value = {0};
    put(&value, "start", position(selection.line, selection.col));
    put(&value, "end", position(selection.end_line, selection.end_col));
    return value;
}

static JsonValue markdown(StrView contents) {
    JsonValue value = {0};
    text(&value, "kind", SV_LIT("markdown"));
    text(&value, "value", contents);
    return value;
}

static JsonValue edit(PascalLspRange selection, StrView replacement) {
    JsonValue value = {0};
    put(&value, "range", range(selection));
    text(&value, "newText", replacement);
    return value;
}

static JsonValue edits_json(const PascalFormatEdits *edits) {
    JsonValue out = array();
    for (size_t i = 0; i < edits->len; ++i) {
        *json_array_push(&out) = edit(edits->items[i].range, str_view(&edits->items[i].text));
    }
    return out;
}

static Str uri_path(StrView uri) {
    return sv_starts_with(uri, SV_LIT("file://")) ? lsp_uri_to_path(uri) : (Str)STR_INIT;
}

static PascalLspDocument *set_document(Server *server, StrView uri, StrView source) {
    Str path = uri_path(uri);
    PascalLspDocument *doc = pascal_lsp_analyze_text(source, str_view(&path));
    str_free(&path);
    PascalLspDocument **slot = strmap_put(&server->documents, uri, NULL);
    pascal_lsp_document_free(*slot);
    *slot = doc;
    return doc;
}

static const PascalLspDocument *document(Server *server, StrView uri) {
    PascalLspDocument *const *slot = strmap_get(&server->documents, uri);
    return slot ? *slot : set_document(server, uri, SV_LIT(""));
}

static void publish(StrView uri, const PascalLspDocument *doc) {
    JsonValue items = array();
    if (doc) {
        PascalSyntaxDiagnostics ds = pascal_lsp_syntax_diagnostics(doc->tree, doc->lines, doc->line_count);
        for (size_t i = 0; i < ds.len; ++i) {
            const PascalSyntaxDiagnostic *diag = &ds.items[i];
            JsonValue *item = json_array_push(&items);
            put(item, "range", range(diag->range));
            number(item, "severity", PASCAL_DIAGNOSTIC_ERROR);
            text(item, "code", sv_from_cstr(diag->code));
            text(item, "source", SV_LIT("pascal"));
            text(item, "message", str_view(&diag->message));
        }
        pascal_lsp_syntax_diagnostics_free(&ds);
    }
    JsonValue note = {0};
    text(&note, "uri", uri);
    put(&note, "diagnostics", items);
    rpc_json_notify(SV_LIT("textDocument/publishDiagnostics"), note);
}

static JsonValue initialize(Server *server, const JsonValue *params) {
    typedef ARRAY(Str) Roots;
    Roots paths = {0};
    const JsonValue *folders = member(params, "workspaceFolders");
    if (folders && folders->type == JSON_ARRAY) {
        for (size_t i = 0; i < folders->len; ++i) {
            Str path = uri_path(string_value(member(&folders->items[i], "uri")));
            if (path.len) array_push(&paths, path);
            else str_free(&path);
        }
    }
    if (!paths.len) {
        Str path = uri_path(string_value(member(params, "rootUri")));
        if (!path.len) str_set(&path, string_value(member(params, "rootPath")));
        if (path.len) array_push(&paths, path);
        else str_free(&path);
    }
    StrView *roots = xcalloc(paths.len, sizeof(*roots));
    for (size_t i = 0; i < paths.len; ++i) roots[i] = str_view(&paths.items[i]);
    pascal_workspace_set_roots(&server->workspace, roots, paths.len);
    free(roots);
    for (size_t i = 0; i < paths.len; ++i) str_free(&paths.items[i]);
    array_free(&paths);
    static const char capabilities[] =
        "{\"capabilities\":{\"positionEncoding\":\"utf-8\","
        "\"textDocumentSync\":{\"openClose\":true,\"change\":1,\"save\":true},"
        "\"completionProvider\":{\"resolveProvider\":false,\"triggerCharacters\":[\".\"]},"
        "\"signatureHelpProvider\":{\"triggerCharacters\":[\"(\",\",\"]},"
        "\"hoverProvider\":true,\"documentSymbolProvider\":true,\"foldingRangeProvider\":true,"
        "\"definitionProvider\":true,\"referencesProvider\":true,\"documentHighlightProvider\":true,"
        "\"renameProvider\":{\"prepareProvider\":true},"
        "\"documentFormattingProvider\":true,\"documentRangeFormattingProvider\":true},"
        "\"serverInfo\":{\"name\":\"mep-pascal-lsp\",\"version\":\"1\"}}";
    JsonValue result = {0};
    json_parse(sv_from_cstr(capabilities), &result);
    return result;
}

static JsonValue completions(Server *server, const PascalLspDocument *doc, int line, int col) {
    PascalCompletionCursor cursor;
    PascalNativeCompletions items = pascal_lsp_completions(&server->workspace, doc, line, col, &cursor);
    JsonValue list = array();
    for (size_t i = 0; i < items.len; ++i) {
        const PascalNativeCompletion *item = &items.items[i];
        JsonValue *value = json_array_push(&list);
        text(value, "label", item->label);
        number(value, "kind", (int)item->kind);
        text(value, "insertText", item->label);
        number(value, "insertTextFormat", 1);
        if (item->detail.len) text(value, "detail", item->detail);
        if (item->documentation.len) put(value, "documentation", markdown(str_view(&item->documentation)));
        Str sort = str_printf("%04zu", i);
        text(value, "sortText", str_view(&sort));
        str_free(&sort);
        put(value, "textEdit", edit((PascalLspRange){line, cursor.replace_start, line, cursor.replace_end}, item->label));
    }
    pascal_resolve_completions_free(&items);
    JsonValue out = {0};
    json_set_bool(json_object_set(&out, SV_LIT("isIncomplete")), false);
    put(&out, "items", list);
    return out;
}

static JsonValue hover(Server *server, const PascalLspDocument *doc, int line, int col) {
    PascalNativeHover result;
    pascal_lsp_hover(&server->workspace, doc, line, col, &result);
    JsonValue out = {0};
    if (result.found) {
        put(&out, "contents", markdown(str_view(&result.text)));
        put(&out, "range", range(result.range));
    }
    str_free(&result.text);
    return out;
}

static JsonValue symbols(const PascalLspDocument *doc) {
    PascalNativeSymbols items = pascal_resolve_symbols(&doc->file->view, doc->lines, doc->line_count);
    JsonValue *nodes = xcalloc(items.len, sizeof(*nodes));
    for (size_t i = items.len; i-- > 0;) {
        const PascalNativeSymbol *symbol = &items.items[i];
        JsonValue node = {0};
        text(&node, "name", str_view(&symbol->name));
        if (symbol->detail.len) text(&node, "detail", symbol->detail);
        number(&node, "kind", (int)symbol->kind);
        put(&node, "range", range(symbol->range));
        put(&node, "selectionRange", range(symbol->selection));
        if (nodes[i].type != JSON_NULL) {
            put(&node, "children", nodes[i]);
            nodes[i] = (JsonValue){0};
        }
        if (symbol->parent >= 0 && (size_t)symbol->parent < items.len) {
            *json_array_push(&nodes[symbol->parent]) = node;
        } else {
            nodes[i] = node;
        }
    }
    JsonValue out = array();
    for (size_t i = 0; i < items.len; ++i) {
        if (items.items[i].parent < 0 && nodes[i].type == JSON_OBJECT) {
            *json_array_push(&out) = nodes[i];
        } else {
            json_free(&nodes[i]);
        }
    }
    free(nodes);
    pascal_resolve_symbols_free(&items);
    return out;
}

static JsonValue folds(const PascalLspDocument *doc) {
    PascalSyntaxFolds items = pascal_lsp_syntax_folds(doc->tree, &doc->lex.tokens);
    JsonValue out = array();
    for (size_t i = 0; i < items.len; ++i) {
        const PascalSyntaxFold *fold = &items.items[i];
        JsonValue *value = json_array_push(&out);
        number(value, "startLine", fold->start_line);
        number(value, "endLine", fold->end_line);
        if (*fold->kind) text(value, "kind", sv_from_cstr(fold->kind));
    }
    array_free(&items);
    return out;
}

static JsonValue definition(Server *server, const PascalLspDocument *doc, StrView uri, int line, int col) {
    PascalNavigationLocations items = pascal_lsp_definition(&server->workspace, doc, line, col);
    JsonValue out = {0};
    for (size_t i = 0; i < items.len; ++i) {
        const PascalNavigationLocation *location = &items.items[i];
        const StrView path = pascal_lsp_location_path(doc, location);
        Str other = path.len ? lsp_path_to_uri(path) : (Str)STR_INIT;
        JsonValue *value = json_array_push(&out);
        text(value, "uri", path.len ? str_view(&other) : uri);
        put(value, "range", range(location->range));
        str_free(&other);
    }
    array_free(&items);
    return out;
}

static JsonValue references(Server *server, const PascalLspDocument *doc, StrView uri, int line, int col,
                             bool include_decl, bool highlights) {
    PascalNavigationReferences items = pascal_lsp_references(&server->workspace, doc, line, col);
    JsonValue out = array();
    for (size_t i = 0; i < items.len; ++i) {
        const PascalNavigationReference *ref = &items.items[i];
        if (!highlights && ref->is_definition && !include_decl) continue;
        JsonValue *value = json_array_push(&out);
        if (!highlights) text(value, "uri", uri);
        put(value, "range", range(ref->range));
        if (highlights) number(value, "kind", ref->is_definition ? 3 : 2);
    }
    array_free(&items);
    return out;
}

static JsonValue prepare_rename(Server *server, const PascalLspDocument *doc, int line, int col) {
    PascalRenameTarget target;
    pascal_lsp_prepare_rename(&server->workspace, doc, line, col, &target);
    JsonValue out = {0};
    if (target.found) {
        put(&out, "range", range(target.range));
        text(&out, "placeholder", target.placeholder);
    }
    return out;
}

static JsonValue signature(Server *server, const PascalLspDocument *doc, int line, int col) {
    PascalNativeSignature result = pascal_lsp_signature(&server->workspace, doc, line, col);
    JsonValue out = {0};
    if (result.found) {
        JsonValue sig = {0}, parameters = array(), signatures = array();
        for (size_t i = 0; i < result.params.len; ++i) {
            text(json_array_push(&parameters), "label", str_view(&result.params.items[i]));
        }
        text(&sig, "label", str_view(&result.label));
        if (result.documentation.len) put(&sig, "documentation", markdown(str_view(&result.documentation)));
        put(&sig, "parameters", parameters);
        *json_array_push(&signatures) = sig;
        put(&out, "signatures", signatures);
        number(&out, "activeSignature", 0);
        number(&out, "activeParameter", result.active_param);
    }
    pascal_resolve_signature_free(&result);
    return out;
}

typedef enum Request {
    REQUEST_UNKNOWN, REQUEST_COMPLETION, REQUEST_HOVER, REQUEST_SYMBOLS, REQUEST_FOLDS, REQUEST_DEFINITION,
    REQUEST_REFERENCES, REQUEST_HIGHLIGHTS, REQUEST_SIGNATURE, REQUEST_PREPARE, REQUEST_RENAME,
    REQUEST_FORMAT, REQUEST_RANGE_FORMAT,
} Request;

static Request request_kind(StrView method) {
    static const char *const names[] = {
        "", "textDocument/completion", "textDocument/hover", "textDocument/documentSymbol", "textDocument/foldingRange",
        "textDocument/definition", "textDocument/references", "textDocument/documentHighlight",
        "textDocument/signatureHelp", "textDocument/prepareRename", "textDocument/rename", "textDocument/formatting",
        "textDocument/rangeFormatting",
    };
    for (size_t i = 1; i < sizeof(names) / sizeof(names[0]); ++i) {
        if (sv_eq_cstr(method, names[i])) return (Request)i;
    }
    return REQUEST_UNKNOWN;
}

static JsonValue query(Server *server, Request kind, const JsonValue *params, StrView uri, Str *error) {
    const PascalLspDocument *doc = document(server, uri);
    const JsonValue *cursor = member(params, "position");
    const int line = int_value(member(cursor, "line")), col = int_value(member(cursor, "character"));
    switch (kind) {
    case REQUEST_COMPLETION: return completions(server, doc, line, col);
    case REQUEST_HOVER: return hover(server, doc, line, col);
    case REQUEST_SYMBOLS: return symbols(doc);
    case REQUEST_FOLDS: return folds(doc);
    case REQUEST_DEFINITION: return definition(server, doc, uri, line, col);
    case REQUEST_REFERENCES: {
        const JsonValue *context = member(params, "context");
        const JsonValue *include = member(context, "includeDeclaration");
        return references(server, doc, uri, line, col, !context || (include && include->type == JSON_BOOL && include->boolean), false);
    }
    case REQUEST_HIGHLIGHTS: return references(server, doc, uri, line, col, true, true);
    case REQUEST_SIGNATURE: return signature(server, doc, line, col);
    case REQUEST_PREPARE: return prepare_rename(server, doc, line, col);
    case REQUEST_RENAME: {
        PascalFormatEdits edits = pascal_lsp_rename(&server->workspace, doc, line, col,
                                                    string_value(member(params, "newName")), error);
        JsonValue changes = {0}, result = {0};
        if (!error->len) {
            *json_object_set(&changes, uri) = edits_json(&edits);
            put(&result, "changes", changes);
        }
        pascal_lsp_format_edits_free(&edits);
        return result;
    }
    case REQUEST_FORMAT:
    case REQUEST_RANGE_FORMAT: {
        const int indent = int_value(member(member(params, "options"), "tabSize"));
        int first = -1, last = -1;
        if (kind == REQUEST_RANGE_FORMAT) {
            const JsonValue *selection = member(params, "range");
            const JsonValue *end = member(selection, "end");
            first = int_value(member(member(selection, "start"), "line"));
            last = int_value(member(end, "line"));
            if (!int_value(member(end, "character")) && last > first) --last;
        }
        PascalFormatEdits edits = pascal_lsp_format_edits(doc->lines, doc->line_count, indent, first, last, error);
        JsonValue result = error->len ? (JsonValue){0} : edits_json(&edits);
        pascal_lsp_format_edits_free(&edits);
        return result;
    }
    default: return (JsonValue){0};
    }
}

static void handle(void *context, StrView method, const JsonValue *id, const JsonValue *params) {
    Server *server = context;
    const JsonValue *td = member(params, "textDocument");
    const StrView uri = string_value(member(td, "uri"));
    if (sv_eq_cstr(method, "initialize")) {
        rpc_json_reply(id, initialize(server, params));
    } else if (sv_eq_cstr(method, "shutdown")) {
        server->shutting_down = true;
        rpc_json_reply(id, (JsonValue){0});
    } else if (sv_eq_cstr(method, "exit")) {
        server->exit_code = server->shutting_down ? 0 : 1;
        server->running = false;
    } else if (sv_eq_cstr(method, "textDocument/didSave")) {
        Str path = uri_path(uri);
        if (path.len) pascal_workspace_index_file(&server->workspace, str_view(&path));
        str_free(&path);
        PascalLspDocument *const *doc = strmap_get(&server->documents, uri);
        if (doc) publish(uri, *doc);
    } else if (sv_eq_cstr(method, "textDocument/didOpen")) {
        publish(uri, set_document(server, uri, string_value(member(td, "text"))));
    } else if (sv_eq_cstr(method, "textDocument/didChange")) {
        const JsonValue *changes = member(params, "contentChanges");
        if (changes && changes->type == JSON_ARRAY && changes->len) {
            set_document(server, uri, string_value(member(&changes->items[changes->len - 1], "text")));
        }
        publish(uri, document(server, uri));
    } else if (sv_eq_cstr(method, "textDocument/didClose")) {
        PascalLspDocument *closed;
        if (strmap_remove(&server->documents, uri, &closed)) pascal_lsp_document_free(closed);
        publish(uri, NULL);
    } else if (id && !sv_eq_cstr(method, "initialized") &&
               !sv_eq_cstr(method, "workspace/didChangeConfiguration") && !sv_eq_cstr(method, "$/setTrace")) {
        if (sv_eq_cstr(method, "completionItem/resolve")) {
            JsonValue result = {0};
            if (params) json_copy(&result, params);
            rpc_json_reply(id, result);
            return;
        }
        const Request kind = request_kind(method);
        Str error = STR_INIT;
        if (kind == REQUEST_UNKNOWN) {
            str_append_cstr(&error, "Unsupported method: ");
            str_append(&error, method);
            rpc_json_reply_error(id, -32601, str_view(&error));
        } else {
            JsonValue result = query(server, kind, params, uri, &error);
            if (error.len) {
                rpc_json_reply_error(id, -32803, str_view(&error));
                json_free(&result);
            } else {
                rpc_json_reply(id, result);
            }
        }
        str_free(&error);
    }
}

static void receive(void *context, StrView body) {
    rpc_json_receive(body, context, handle);
}

static bool running(void *context) { return ((Server *)context)->running; }

int main(int argc, char **argv) {
    rpc_stdio_set_binary();
    if (argc > 1 && !sv_eq_cstr(sv_from_cstr(argv[1]), "--stdio")) return pascal_lsp_cli(argc - 1, argv + 1);
    Server server = {.running = true, .exit_code = 1};
    pascal_workspace_init(&server.workspace);
    strmap_init(&server.documents, sizeof(PascalLspDocument *));
    rpc_stdio_run(&server, running, receive);
    for (size_t i = 0; i < strmap_len(&server.documents); ++i) {
        PascalLspDocument **doc = strmap_value_at(&server.documents, i);
        pascal_lsp_document_free(*doc);
    }
    strmap_free(&server.documents);
    pascal_workspace_free(&server.workspace);
    return server.exit_code;
}
