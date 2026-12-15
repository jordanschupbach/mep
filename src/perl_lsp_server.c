// Perl stdio language server. All request positions are UTF-8 byte columns.
#include "perl_lsp_cli.h"

#include <limits.h>
#include <string.h>

#include "base/mem.h"
#include "lsp_uri.h"
#include "rpc_json.h"
#include "rpc_stdio.h"

typedef struct {
    PerlLspDocument *analysis;
    PerlSyntaxDiagnostics lint;
} OpenDocument;

typedef struct Server {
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

static JsonValue range(PerlLspRange selection) {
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

static JsonValue edit(PerlLspRange selection, StrView replacement) {
    JsonValue value = {0};
    put(&value, "range", range(selection));
    text(&value, "newText", replacement);
    return value;
}

static JsonValue edits_json(const PerlFormatEdits *edits) {
    JsonValue out = array();
    for (size_t i = 0; i < edits->len; ++i) {
        *json_array_push(&out) = edit(edits->items[i].range, str_view(&edits->items[i].text));
    }
    return out;
}

static Str uri_path(StrView uri) {
    return sv_starts_with(uri, SV_LIT("file://")) ? lsp_uri_to_path(uri) : (Str)STR_INIT;
}

static void close_document(OpenDocument *doc) {
    perl_lsp_document_free(doc->analysis);
    perl_lsp_syntax_diagnostics_free(&doc->lint);
}

static OpenDocument *set_document(Server *server, StrView uri, StrView source) {
    Str path = uri_path(uri);
    PerlLspDocument *doc = perl_lsp_analyze_text(source, str_view(&path));
    str_free(&path);
    OpenDocument *slot = strmap_put(&server->documents, uri, NULL);
    close_document(slot);
    *slot = (OpenDocument){.analysis = doc};
    return slot;
}

static OpenDocument *document(Server *server, StrView uri) {
    OpenDocument *slot = strmap_get(&server->documents, uri);
    return slot ? slot : set_document(server, uri, SV_LIT(""));
}

static void check_document(OpenDocument *doc, StrView path) {
    size_t count;
    const StrView *lines = perl_lsp_document_lines(doc->analysis, &count);
    perl_lsp_syntax_diagnostics_free(&doc->lint);
    doc->lint = perl_lsp_perl_check(path, lines, count);
}

static void publish(StrView uri, const OpenDocument *doc) {
    JsonValue items = array();
    if (doc) {
        PerlSyntaxDiagnostics syntax = perl_lsp_diagnostics(doc->analysis);
        const PerlSyntaxDiagnostics *ds = &syntax;
        if (!syntax.len && !perl_lsp_is_prolog(doc->analysis)) ds = &doc->lint;
        for (size_t i = 0; i < ds->len; ++i) {
            const PerlSyntaxDiagnostic *diag = &ds->items[i];
            JsonValue *item = json_array_push(&items);
            put(item, "range", range(diag->range));
            number(item, "severity", 1);
            text(item, "code", sv_from_cstr(diag->code));
            text(item, "source", SV_LIT("perl"));
            text(item, "message", str_view(&diag->message));
        }
        perl_lsp_syntax_diagnostics_free(&syntax);
    }
    JsonValue note = {0};
    text(&note, "uri", uri);
    put(&note, "diagnostics", items);
    rpc_json_notify(SV_LIT("textDocument/publishDiagnostics"), note);
}

static JsonValue initialize(const JsonValue *params) {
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
    perl_lsp_workspace_set(roots, paths.len);
    free(roots);
    for (size_t i = 0; i < paths.len; ++i) str_free(&paths.items[i]);
    array_free(&paths);
    static const char capabilities[] =
        "{\"capabilities\":{\"positionEncoding\":\"utf-8\","
        "\"textDocumentSync\":{\"openClose\":true,\"change\":1,\"save\":true},"
        "\"completionProvider\":{\"resolveProvider\":false,\"triggerCharacters\":[\">\",\":\",\"$\",\"@\",\"%\"]},"
        "\"signatureHelpProvider\":{\"triggerCharacters\":[\"(\",\",\"]},"
        "\"hoverProvider\":true,\"documentSymbolProvider\":true,\"foldingRangeProvider\":true,"
        "\"definitionProvider\":true,\"referencesProvider\":true,\"documentHighlightProvider\":true,"
        "\"renameProvider\":{\"prepareProvider\":true},"
        "\"documentFormattingProvider\":true,\"documentRangeFormattingProvider\":true},"
        "\"serverInfo\":{\"name\":\"mep-perl-lsp\",\"version\":\"1\"}}";
    JsonValue result = {0};
    json_parse(sv_from_cstr(capabilities), &result);
    return result;
}

static JsonValue completions(const PerlLspDocument *doc, int line, int col) {
    PerlCompletions items = perl_lsp_complete_at(doc, line, col);
    JsonValue list = array();
    for (size_t i = 0; i < items.len; ++i) {
        const PerlCompletion *item = &items.items[i];
        JsonValue *value = json_array_push(&list);
        text(value, "label", str_view(&item->label));
        number(value, "kind", (int)item->kind);
        text(value, "insertText", str_view(&item->label));
        number(value, "insertTextFormat", 1);
        if (item->detail.len) text(value, "detail", str_view(&item->detail));
        if (item->documentation.len) put(value, "documentation", markdown(str_view(&item->documentation)));
        Str sort = str_printf("%04zu", i);
        text(value, "sortText", str_view(&sort));
        str_free(&sort);
        put(value, "textEdit", edit((PerlLspRange){line, item->replace_start, line, item->replace_end}, str_view(&item->label)));
    }
    perl_lsp_completions_free(&items);
    JsonValue out = {0};
    json_set_bool(json_object_set(&out, SV_LIT("isIncomplete")), false);
    put(&out, "items", list);
    return out;
}

static JsonValue hover(const PerlLspDocument *doc, int line, int col) {
    PerlHover result = perl_lsp_hover(doc, line, col);
    JsonValue out = {0};
    if (result.text.len) {
        put(&out, "contents", markdown(str_view(&result.text)));
        put(&out, "range", range(result.range));
    }
    str_free(&result.text);
    return out;
}

static JsonValue symbols(const PerlLspDocument *doc) {
    PerlSymbols items = perl_lsp_symbols(doc);
    JsonValue *nodes = xcalloc(items.len, sizeof(*nodes));
    for (size_t i = items.len; i-- > 0;) {
        const PerlSymbol *symbol = &items.items[i];
        JsonValue node = {0};
        text(&node, "name", symbol->name);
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
    perl_lsp_symbols_free(&items);
    return out;
}

static JsonValue folds(const PerlLspDocument *doc) {
    PerlSyntaxFolds items = perl_lsp_folds(doc);
    JsonValue out = array();
    for (size_t i = 0; i < items.len; ++i) {
        const PerlSyntaxFold *fold = &items.items[i];
        JsonValue *value = json_array_push(&out);
        number(value, "startLine", fold->start_line);
        number(value, "endLine", fold->end_line);
        if (*fold->kind) text(value, "kind", sv_from_cstr(fold->kind));
    }
    array_free(&items);
    return out;
}

static JsonValue definition(const PerlLspDocument *doc, StrView uri, int line, int col) {
    PerlLocations items = perl_lsp_definition(doc, line, col);
    JsonValue out = {0};
    for (size_t i = 0; i < items.len; ++i) {
        const PerlLocation *location = &items.items[i];
        const StrView path = str_view(&location->path);
        Str other = path.len ? lsp_path_to_uri(path) : (Str)STR_INIT;
        JsonValue *value = json_array_push(&out);
        text(value, "uri", path.len ? str_view(&other) : uri);
        put(value, "range", range(location->range));
        str_free(&other);
    }
    perl_lsp_locations_free(&items);
    return out;
}

static JsonValue references(const PerlLspDocument *doc, StrView uri, int line, int col,
                             bool include_decl, bool highlights) {
    PerlLspOccurrences items = perl_lsp_references(doc, line, col);
    JsonValue out = array();
    for (size_t i = 0; i < items.len; ++i) {
        const PerlLspOccurrence *ref = &items.items[i];
        if (!highlights && ref->declaration && !include_decl) continue;
        JsonValue *value = json_array_push(&out);
        if (!highlights) text(value, "uri", uri);
        put(value, "range", range(ref->range));
        if (highlights) number(value, "kind", ref->declaration ? 3 : 2);
    }
    array_free(&items);
    return out;
}

static JsonValue prepare_rename(const PerlLspDocument *doc, int line, int col) {
    PerlRenameTarget target = perl_lsp_prepare_rename(doc, line, col);
    JsonValue out = {0};
    if (target.found) {
        put(&out, "range", range(target.range));
        text(&out, "placeholder", str_view(&target.placeholder));
    }
    str_free(&target.placeholder);
    return out;
}

static JsonValue signature(const PerlLspDocument *doc, int line, int col) {
    PerlSignatureHelp result = perl_lsp_signature(doc, line, col);
    JsonValue out = {0};
    if (result.label.len) {
        JsonValue sig = {0}, parameters = array(), signatures = array();
        for (size_t i = 0; result.params && i < result.params->len; ++i) {
            text(json_array_push(&parameters), "label", str_view(&result.params->items[i]));
        }
        text(&sig, "label", str_view(&result.label));
        if (result.documentation.len) put(&sig, "documentation", markdown(str_view(&result.documentation)));
        put(&sig, "parameters", parameters);
        *json_array_push(&signatures) = sig;
        put(&out, "signatures", signatures);
        number(&out, "activeSignature", 0);
        number(&out, "activeParameter", result.active_param);
    }
    str_free(&result.label);
    str_free(&result.documentation);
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
    const PerlLspDocument *doc = document(server, uri)->analysis;
    const JsonValue *cursor = member(params, "position");
    const int line = int_value(member(cursor, "line")), col = int_value(member(cursor, "character"));
    switch (kind) {
    case REQUEST_COMPLETION: return completions(doc, line, col);
    case REQUEST_HOVER: return hover(doc, line, col);
    case REQUEST_SYMBOLS: return symbols(doc);
    case REQUEST_FOLDS: return folds(doc);
    case REQUEST_DEFINITION: return definition(doc, uri, line, col);
    case REQUEST_REFERENCES: {
        const JsonValue *context = member(params, "context");
        const JsonValue *include = member(context, "includeDeclaration");
        return references(doc, uri, line, col, !context || (include && include->type == JSON_BOOL && include->boolean), false);
    }
    case REQUEST_HIGHLIGHTS: return references(doc, uri, line, col, true, true);
    case REQUEST_SIGNATURE: return signature(doc, line, col);
    case REQUEST_PREPARE: return prepare_rename(doc, line, col);
    case REQUEST_RENAME: {
        PerlFormatEdits edits = perl_lsp_rename(doc, line, col,
                                                    string_value(member(params, "newName")), error);
        JsonValue changes = {0}, result = {0};
        if (!error->len) {
            *json_object_set(&changes, uri) = edits_json(&edits);
            put(&result, "changes", changes);
        }
        perl_lsp_format_edits_free(&edits);
        return result;
    }
    case REQUEST_FORMAT:
    case REQUEST_RANGE_FORMAT: {
        int first = -1, last = -1;
        if (kind == REQUEST_RANGE_FORMAT) {
            const JsonValue *selection = member(params, "range");
            const JsonValue *end = member(selection, "end");
            first = int_value(member(member(selection, "start"), "line"));
            last = int_value(member(end, "line"));
            if (!int_value(member(end, "character")) && last > first) --last;
        }
        size_t count;
        const StrView *lines = perl_lsp_document_lines(doc, &count);
        PerlFormatEdits edits = perl_lsp_format_edits(lines, count, 0, first, last, error);
        JsonValue result = error->len ? (JsonValue){0} : edits_json(&edits);
        perl_lsp_format_edits_free(&edits);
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
        rpc_json_reply(id, initialize(params));
    } else if (sv_eq_cstr(method, "shutdown")) {
        server->shutting_down = true;
        rpc_json_reply(id, (JsonValue){0});
    } else if (sv_eq_cstr(method, "exit")) {
        server->exit_code = server->shutting_down ? 0 : 1;
        server->running = false;
    } else if (sv_eq_cstr(method, "textDocument/didSave")) {
        Str path = uri_path(uri);
        if (path.len) perl_lsp_workspace_index_file(str_view(&path));
        OpenDocument *doc = strmap_get(&server->documents, uri);
        if (doc) {
            check_document(doc, str_view(&path));
            publish(uri, doc);
        }
        str_free(&path);
    } else if (sv_eq_cstr(method, "textDocument/didOpen")) {
        OpenDocument *doc = set_document(server, uri, string_value(member(td, "text")));
        Str path = uri_path(uri);
        check_document(doc, str_view(&path));
        str_free(&path);
        publish(uri, doc);
    } else if (sv_eq_cstr(method, "textDocument/didChange")) {
        const JsonValue *changes = member(params, "contentChanges");
        OpenDocument *doc;
        if (changes && changes->type == JSON_ARRAY && changes->len) {
            doc = set_document(server, uri, string_value(member(&changes->items[changes->len - 1], "text")));
        } else {
            doc = document(server, uri);
            perl_lsp_syntax_diagnostics_free(&doc->lint);
        }
        publish(uri, doc);
    } else if (sv_eq_cstr(method, "textDocument/didClose")) {
        OpenDocument closed;
        if (strmap_remove(&server->documents, uri, &closed)) close_document(&closed);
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
    if (argc > 1 && !sv_eq_cstr(sv_from_cstr(argv[1]), "--stdio")) return perl_lsp_cli(argc - 1, argv + 1);
    Server server = {.running = true, .exit_code = 1};
    strmap_init(&server.documents, sizeof(OpenDocument));
    rpc_stdio_run(&server, running, receive);
    for (size_t i = 0; i < strmap_len(&server.documents); ++i) {
        close_document(strmap_value_at(&server.documents, i));
    }
    strmap_free(&server.documents);
    return server.exit_code;
}
