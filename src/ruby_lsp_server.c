// Ruby LSP transport and document lifecycle. Positions are UTF-8 byte columns.
#include "ruby_lsp_wire.h"

#include "base/map.h"
#include "lsp_uri.h"
#include "rpc_json.h"
#include "rpc_stdio.h"
#include "ruby_lsp_cache.h"

typedef struct {
    StrMap docs;
    bool running, shutting_down;
    int exit_code;
} Server;

static const JsonValue *member(const JsonValue *value, const char *key) {
    return value ? json_object_get(value, sv_from_cstr(key)) : NULL;
}

static StrView string_value(const JsonValue *value) {
    return value && value->type == JSON_STRING ? str_view(&value->string) : (StrView){0};
}

static Str file_path(StrView uri) {
    return sv_starts_with(uri, SV_LIT("file://")) ? lsp_uri_to_path(uri) : (Str){0};
}

static JsonValue initialize(const JsonValue *params) {
    Str root = file_path(string_value(member(params, "rootUri")));
    StrView path = root.len ? str_view(&root) : string_value(member(params, "rootPath"));
    if (path.len) ruby_index_set_workspace(path);
    str_free(&root);
    static const char capabilities[] =
        "{\"capabilities\":{\"positionEncoding\":\"utf-8\","
        "\"textDocumentSync\":{\"openClose\":true,\"change\":1,\"save\":false},"
        "\"completionProvider\":{\"resolveProvider\":false,\"triggerCharacters\":[\".\"]},"
        "\"signatureHelpProvider\":{\"triggerCharacters\":[\"(\",\",\"]},"
        "\"hoverProvider\":true,\"documentSymbolProvider\":true,\"foldingRangeProvider\":true,"
        "\"definitionProvider\":true,\"referencesProvider\":true,\"documentHighlightProvider\":true,"
        "\"renameProvider\":{\"prepareProvider\":true},\"documentFormattingProvider\":true,"
        "\"documentRangeFormattingProvider\":true},\"serverInfo\":{\"name\":\"mep-ruby-lsp\",\"version\":\"1\"}}";
    JsonValue result = {0};
    json_parse(sv_from_cstr(capabilities), &result);
    return result;
}

static RubyWireDocument *set_document(Server *server, StrView uri, StrView source) {
    Str path = file_path(uri);
    RubyWireDocument *doc = ruby_wire_document_new(str_view(&path), source);
    str_free(&path);
    RubyWireDocument **slot = strmap_put(&server->docs, uri, NULL);
    ruby_wire_document_free(*slot);
    *slot = doc;
    return doc;
}

static const RubyWireDocument *document(Server *server, StrView uri) {
    RubyWireDocument *const *slot = strmap_get(&server->docs, uri);
    return slot ? *slot : set_document(server, uri, (StrView){0});
}

static void publish(StrView uri, const RubyWireDocument *doc) {
    JsonValue note = {0};
    json_set_string(json_object_set(&note, SV_LIT("uri")), uri);
    JsonValue *diagnostics = json_object_set(&note, SV_LIT("diagnostics"));
    if (doc) *diagnostics = ruby_wire_diagnostics(doc);
    else json_set_array(diagnostics);
    rpc_json_notify(SV_LIT("textDocument/publishDiagnostics"), note);
}

static bool request_kind(StrView method, RubyWireRequest *kind) {
    static const struct { const char *method; RubyWireRequest kind; } requests[] = {
        {"textDocument/completion", RUBY_WIRE_COMPLETION},
        {"textDocument/hover", RUBY_WIRE_HOVER},
        {"textDocument/documentSymbol", RUBY_WIRE_SYMBOLS},
        {"textDocument/foldingRange", RUBY_WIRE_FOLDS},
        {"textDocument/definition", RUBY_WIRE_DEFINITION},
        {"textDocument/references", RUBY_WIRE_REFERENCES},
        {"textDocument/documentHighlight", RUBY_WIRE_HIGHLIGHTS},
        {"textDocument/signatureHelp", RUBY_WIRE_SIGNATURE},
        {"textDocument/prepareRename", RUBY_WIRE_PREPARE_RENAME},
        {"textDocument/rename", RUBY_WIRE_RENAME},
        {"textDocument/formatting", RUBY_WIRE_FORMAT},
        {"textDocument/rangeFormatting", RUBY_WIRE_FORMAT},
    };
    for (size_t i = 0; i < sizeof(requests) / sizeof(requests[0]); ++i) {
        if (sv_eq_cstr(method, requests[i].method)) {
            *kind = requests[i].kind;
            return true;
        }
    }
    return false;
}

static void request(Server *server, StrView method, StrView uri, const JsonValue *id, const JsonValue *params) {
    if (sv_eq_cstr(method, "completionItem/resolve")) {
        JsonValue result = {0};
        if (params) json_copy(&result, params);
        rpc_json_reply(id, result);
        return;
    }
    RubyWireRequest kind;
    Str error = {0};
    if (!request_kind(method, &kind)) {
        str_append_cstr(&error, "Unsupported method: ");
        str_append(&error, method);
        rpc_json_reply_error(id, -32601, str_view(&error));
    } else {
        JsonValue result = ruby_wire_query(document(server, uri), kind, params, &error);
        if (error.len) {
            rpc_json_reply_error(id, -32803, str_view(&error));
            json_free(&result);
        } else {
            rpc_json_reply(id, result);
        }
    }
    str_free(&error);
}

static void handle(void *context, StrView method, const JsonValue *id, const JsonValue *params) {
    Server *server = context;
    const JsonValue *td = member(params, "textDocument");
    StrView uri = string_value(member(td, "uri"));
    if (sv_eq_cstr(method, "initialize")) {
        rpc_json_reply(id, initialize(params));
    } else if (sv_eq_cstr(method, "shutdown")) {
        server->shutting_down = true;
        rpc_json_reply(id, (JsonValue){0});
    } else if (sv_eq_cstr(method, "exit")) {
        server->exit_code = server->shutting_down ? 0 : 1;
        server->running = false;
    } else if (sv_eq_cstr(method, "textDocument/didOpen")) {
        publish(uri, set_document(server, uri, string_value(member(td, "text"))));
    } else if (sv_eq_cstr(method, "textDocument/didChange")) {
        const JsonValue *changes = member(params, "contentChanges");
        if (changes && changes->type == JSON_ARRAY && changes->len) {
            set_document(server, uri, string_value(member(&changes->items[changes->len - 1], "text")));
        }
        publish(uri, document(server, uri));
    } else if (sv_eq_cstr(method, "textDocument/didClose")) {
        RubyWireDocument *closed;
        if (strmap_remove(&server->docs, uri, &closed)) ruby_wire_document_free(closed);
        publish(uri, NULL);
    } else if (id && !sv_eq_cstr(method, "initialized") &&
               !sv_eq_cstr(method, "workspace/didChangeConfiguration") &&
               !sv_eq_cstr(method, "$/setTrace") && !sv_eq_cstr(method, "textDocument/didSave")) {
        request(server, method, uri, id, params);
    }
}

static void receive(void *context, StrView body) { rpc_json_receive(body, context, handle); }
static bool running(void *context) { return ((Server *)context)->running; }

int main(int argc, char **argv) {
    rpc_stdio_set_binary();
    if (argc > 1 && !sv_eq_cstr(sv_from_cstr(argv[1]), "--stdio")) return ruby_wire_cli(argc, argv);
    Server server = {.running = true, .exit_code = 1};
    strmap_init(&server.docs, sizeof(RubyWireDocument *));
    rpc_stdio_run(&server, running, receive);
    for (size_t i = 0; i < strmap_len(&server.docs); ++i) {
        RubyWireDocument **slot = strmap_value_at(&server.docs, i);
        ruby_wire_document_free(*slot);
    }
    strmap_free(&server.docs);
    return server.exit_code;
}
