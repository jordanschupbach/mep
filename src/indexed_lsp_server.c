// Stdio transport for language servers with a workspace index and full sync.
#include "indexed_lsp_server.h"
#include "base/map.h"
#include "lsp_uri.h"
#include "rpc_json.h"
#include "rpc_stdio.h"
#include <stdlib.h>

typedef struct {
    Str source, path;
    IndexedDocument *analysis;
} OpenDocument;
typedef struct {
    IndexedWorkspace *ws;
    StrMap docs;
    bool running, shutdown;
    int status;
} Server;
static void close_document(OpenDocument *d) {
    if (d->analysis) indexed_document_free(d->analysis);
    str_free(&d->source);
    str_free(&d->path);
    *d = (OpenDocument){0};
}
static Str uri_path(StrView uri) {
    if (sv_starts_with(uri, SV_LIT("file://"))) return lsp_uri_to_path(uri);
    return indexed_language == INDEXED_SCHEME ? str_from(uri) : (Str){0};
}
static OpenDocument *set_document(Server *s, StrView uri, StrView source) {
    bool added = false;
    OpenDocument *d = strmap_put(&s->docs, uri, &added);
    if (!added) close_document(d);
    d->source = str_from(source);
    d->path = uri_path(uri);
    d->analysis = indexed_analyze(s->ws, str_view(&d->source), str_view(&d->path));
    return d;
}
static const JsonValue *get(const JsonValue *v, const char *name) {
    return v ? json_object_get(v, sv_from_cstr(name)) : NULL;
}
static StrView string(const JsonValue *v, const char *key) {
    const JsonValue *f = get(v, key);
    return f && f->type == JSON_STRING ? str_view(&f->string) : SV_LIT("");
}
static void initialize(Server *s, const JsonValue *p) {
    StrList roots = {0};
    const JsonValue *folders = get(p, "workspaceFolders");
    if (folders && folders->type == JSON_ARRAY)
        for (size_t i = 0; i < folders->len; i++) {
            Str path = uri_path(string(&folders->items[i], "uri"));
            if (path.len) strlist_push(&roots, str_view(&path));
            str_free(&path);
        }
    if (!roots.len) {
        Str path = uri_path(string(p, "rootUri"));
        StrView root = path.len                             ? str_view(&path)
                       : indexed_language == INDEXED_SCHEME ? SV_LIT("")
                                                            : string(p, "rootPath");
        if (root.len) strlist_push(&roots, root);
        str_free(&path);
    }
    indexed_set_workspace(s->ws, &roots);
    strlist_free(&roots);
}
static JsonValue capabilities(void) {
    JsonValue result = {0};
    JsonValue *caps = json_object_set(&result, SV_LIT("capabilities"));
    json_set_string(json_object_set(caps, SV_LIT("positionEncoding")), SV_LIT("utf-8"));
    JsonValue *sync = json_object_set(caps, SV_LIT("textDocumentSync"));
    json_set_bool(json_object_set(sync, SV_LIT("openClose")), true);
    json_set_number(json_object_set(sync, SV_LIT("change")), 1);
    json_set_bool(json_object_set(sync, SV_LIT("save")), indexed_language != INDEXED_SCHEME);
    JsonValue *completion = json_object_set(caps, SV_LIT("completionProvider"));
    json_set_bool(json_object_set(completion, SV_LIT("resolveProvider")), false);
    json_set_string(json_array_push(json_object_set(completion, SV_LIT("triggerCharacters"))), SV_LIT("."));
    JsonValue *signature = json_object_set(caps, SV_LIT("signatureHelpProvider"));
    JsonValue *triggers = json_object_set(signature, SV_LIT("triggerCharacters"));
    json_set_string(json_array_push(triggers), SV_LIT("("));
    json_set_string(json_array_push(triggers), SV_LIT(","));
    const char *const features[] = {"hoverProvider",      "documentSymbolProvider", "foldingRangeProvider",
                                    "definitionProvider", "referencesProvider",     "documentHighlightProvider"};
    for (size_t i = 0; i < sizeof(features) / sizeof(*features); i++)
        json_set_bool(json_object_set(caps, sv_from_cstr(features[i])), true);
    JsonValue *rename = json_object_set(caps, SV_LIT("renameProvider"));
    json_set_bool(json_object_set(rename, SV_LIT("prepareProvider")), true);
    if (indexed_formatter.available)
        json_set_bool(json_object_set(caps, SV_LIT("documentFormattingProvider")), indexed_formatter.available());
    if (indexed_language == INDEXED_SWIFT || indexed_language == INDEXED_SCHEME)
        json_set_bool(json_object_set(caps, SV_LIT("documentRangeFormattingProvider")), true);
    JsonValue *info = json_object_set(&result, SV_LIT("serverInfo"));
    Str name = {0};
    str_appendf(&name, "mep-%s-lsp", indexed_name);
    json_set_string(json_object_set(info, SV_LIT("name")), str_view(&name));
    str_free(&name);
    json_set_string(json_object_set(info, SV_LIT("version")), SV_LIT("1"));
    return result;
}
static void publish(StrView uri, OpenDocument *d, bool lint) {
    Arena arena = {0};
    IndexedDiagnostics ds = {0};
    if (d)
        ds = indexed_collect_diagnostics((IndexedQuery){.arena = &arena, .doc = d->analysis}, str_view(&d->source),
                                         str_view(&d->path), lint, false);
    JsonValue note = {0};
    json_set_string(json_object_set(&note, SV_LIT("uri")), uri);
    *json_object_set(&note, SV_LIT("diagnostics")) = indexed_diagnostics_json(ds);
    rpc_json_notify(SV_LIT("textDocument/publishDiagnostics"), note);
    arena_free(&arena);
}
static void handle(void *context, StrView method, const JsonValue *id, const JsonValue *p) {
    Server *s = context;
    if (sv_eq_cstr(method, "initialize")) {
        initialize(s, p);
        rpc_json_reply(id, capabilities());
        return;
    }
    if (sv_eq_cstr(method, "shutdown")) {
        s->shutdown = true;
        rpc_json_reply(id, (JsonValue){0});
        return;
    }
    if (sv_eq_cstr(method, "exit")) {
        s->running = false;
        s->status = s->shutdown ? 0 : 1;
        return;
    }
    if (sv_eq_cstr(method, "initialized") || sv_eq_cstr(method, "workspace/didChangeConfiguration") ||
        sv_eq_cstr(method, "$/setTrace"))
        return;
    const JsonValue *doc = get(p, "textDocument");
    StrView uri = string(doc, "uri");
    OpenDocument *d = strmap_get(&s->docs, uri);
    if (sv_eq_cstr(method, "textDocument/didClose")) {
        if (d) {
            close_document(d);
            strmap_remove(&s->docs, uri, NULL);
        }
        publish(uri, NULL, false);
        return;
    }
    if (sv_eq_cstr(method, "textDocument/didSave")) {
        if (indexed_language == INDEXED_SCHEME) return;
        Str path = uri_path(uri);
        if (path.len) indexed_index_file(s->ws, str_view(&path));
        str_free(&path);
        if (d) publish(uri, d, true);
        return;
    }
    if (sv_eq_cstr(method, "textDocument/didOpen")) {
        publish(uri, set_document(s, uri, string(doc, "text")), true);
        return;
    }
    if (sv_eq_cstr(method, "textDocument/didChange")) {
        const JsonValue *changes = get(p, "contentChanges");
        if (changes && changes->type == JSON_ARRAY && changes->len)
            d = set_document(s, uri, string(&changes->items[changes->len - 1], "text"));
        if (!d) d = set_document(s, uri, SV_LIT(""));
        publish(uri, d, false);
        return;
    }
    if (!id) return;
    if (!d) d = set_document(s, uri, SV_LIT(""));
    Arena arena = {0};
    Str error = {0};
    int code = 0;
    JsonValue out = indexed_response((IndexedQuery){.arena = &arena, .doc = d->analysis}, method, uri,
                                     str_view(&d->path), str_view(&d->source), p, &error, &code);
    if (error.len) {
        json_free(&out);
        rpc_json_reply_error(id, code, str_view(&error));
    } else
        rpc_json_reply(id, out);
    str_free(&error);
    arena_free(&arena);
}
static bool running(void *context) {
    return ((Server *)context)->running;
}
static void receive(void *context, StrView body) {
    rpc_json_receive(body, context, handle);
}
int main(int argc, char **argv) {
    rpc_stdio_set_binary();
    Server s = {.ws = indexed_workspace_new(), .running = true, .status = 1};
    if (argc > 1 && !sv_eq_cstr(sv_from_cstr(argv[1]), "--stdio"))
        s.status = indexed_cli(s.ws, argc - 1, argv + 1);
    else {
        strmap_init(&s.docs, sizeof(OpenDocument));
        rpc_stdio_run(&s, running, receive);
        for (size_t i = 0; i < strmap_len(&s.docs); i++)
            close_document(strmap_value_at(&s.docs, i));
        strmap_free(&s.docs);
    }
    indexed_workspace_free(s.ws);
    return s.status;
}
