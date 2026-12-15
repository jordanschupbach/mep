// Octave language server and command-line tools.
#include "octave_lsp_cli.h"
#include "octave_lsp_responses.h"

#include "base/map.h"
#include "base/mem.h"
#include "octave_lsp_paths.h"
#include "rpc_json.h"
#include "rpc_stdio.h"

#include <limits.h>

typedef struct Server {
    StrMap documents;
    bool running, shutting_down;
    int exit_code;
} Server;

static const JsonValue *member(const JsonValue *value, StrView key) {
    return value ? json_object_get(value, key) : NULL;
}

static StrView string_value(const JsonValue *value) {
    return value && value->type == JSON_STRING ? str_view(&value->string) : SV_LIT("");
}

static int int_value(const JsonValue *value) {
    if (!value || value->type != JSON_NUMBER) return 0;
    return value->number > (double)INT_MIN - 1 && value->number < (double)INT_MAX + 1 ? (int)value->number : INT_MIN;
}

static void free_document(OctaveLspNativeDocument *doc) {
    if (!doc) return;
    octave_lsp_document_free(doc);
    free(doc);
}

static const OctaveLspNativeDocument *set_document(Server *server, StrView uri, StrView text) {
    OctaveLspNativeDocument *doc = xmalloc(sizeof(*doc));
    octave_lsp_document_build_text(text, uri, doc);
    OctaveLspNativeDocument **slot = strmap_put(&server->documents, uri, NULL);
    free_document(*slot);
    *slot = doc;
    return doc;
}

static const OctaveLspNativeDocument *document(Server *server, StrView uri) {
    OctaveLspNativeDocument *const *slot = strmap_get(&server->documents, uri);
    return slot ? *slot : set_document(server, uri, SV_LIT(""));
}

static void publish(StrView uri, JsonValue diagnostics) {
    JsonValue params = {0};
    json_set_string(json_object_set(&params, SV_LIT("uri")), uri);
    *json_object_set(&params, SV_LIT("diagnostics")) = diagnostics;
    rpc_json_notify(SV_LIT("textDocument/publishDiagnostics"), params);
}

static void add_uri_path(StrList *dirs, const JsonValue *uri) {
    Str path = {0};
    octave_lsp_uri_to_path(string_value(uri), &path);
    strlist_push(dirs, str_view(&path));
    str_free(&path);
}

static void set_search_path(const JsonValue *params) {
    StrList dirs = {0};
    const JsonValue *folders = member(params, SV_LIT("workspaceFolders"));
    if (folders && folders->type == JSON_ARRAY) {
        for (size_t i = 0; i < folders->len; ++i) add_uri_path(&dirs, member(&folders->items[i], SV_LIT("uri")));
    }
    const JsonValue *root = member(params, SV_LIT("rootUri"));
    if (!dirs.len && root && root->type == JSON_STRING) add_uri_path(&dirs, root);
    octave_lsp_env_path(&dirs);
    StrView *views = xcalloc(dirs.len, sizeof(*views));
    for (size_t i = 0; i < dirs.len; ++i) views[i] = str_view(&dirs.items[i]);
    octave_lsp_set_search_path(views, dirs.len);
    free(views);
    strlist_free(&dirs);
}

static JsonValue capabilities(void) {
    static const char text[] =
        "{\"capabilities\":{\"positionEncoding\":\"utf-8\","
        "\"textDocumentSync\":{\"openClose\":true,\"change\":1,\"save\":false},"
        "\"completionProvider\":{\"resolveProvider\":false,\"triggerCharacters\":[\".\"]},"
        "\"signatureHelpProvider\":{\"triggerCharacters\":[\"(\",\",\"]},"
        "\"hoverProvider\":true,\"documentSymbolProvider\":true,\"foldingRangeProvider\":true,"
        "\"definitionProvider\":true,\"referencesProvider\":true,\"documentHighlightProvider\":true,"
        "\"renameProvider\":{\"prepareProvider\":true},"
        "\"documentFormattingProvider\":true,\"documentRangeFormattingProvider\":true},"
        "\"serverInfo\":{\"name\":\"mep-octave-lsp\",\"version\":\"1\"}}";
    JsonValue result = {0};
    json_parse(sv_from_cstr(text), &result);
    return result;
}

static bool query_kind(StrView method, OctaveLspRequest *kind) {
    static const struct {
        const char *name;
        OctaveLspRequest kind;
    } methods[] = {
        {"textDocument/completion", OCTAVE_REQUEST_COMPLETION},
        {"textDocument/hover", OCTAVE_REQUEST_HOVER},
        {"textDocument/documentSymbol", OCTAVE_REQUEST_SYMBOLS},
        {"textDocument/foldingRange", OCTAVE_REQUEST_FOLDS},
        {"textDocument/definition", OCTAVE_REQUEST_DEFINITION},
        {"textDocument/references", OCTAVE_REQUEST_REFERENCES},
        {"textDocument/documentHighlight", OCTAVE_REQUEST_HIGHLIGHTS},
        {"textDocument/signatureHelp", OCTAVE_REQUEST_SIGNATURE},
        {"textDocument/prepareRename", OCTAVE_REQUEST_PREPARE_RENAME},
        {"textDocument/rename", OCTAVE_REQUEST_RENAME},
        {"textDocument/formatting", OCTAVE_REQUEST_FORMAT},
        {"textDocument/rangeFormatting", OCTAVE_REQUEST_FORMAT},
    };
    for (size_t i = 0; i < sizeof(methods) / sizeof(*methods); ++i) {
        if (!sv_eq_cstr(method, methods[i].name)) continue;
        *kind = methods[i].kind;
        return true;
    }
    return false;
}

static void handle_query(Server *server, OctaveLspRequest kind, StrView uri, const JsonValue *id,
                         const JsonValue *params) {
    const JsonValue *pos = member(params, SV_LIT("position"));
    const JsonValue *options = member(params, SV_LIT("context"));
    const JsonValue *include = member(options, SV_LIT("includeDeclaration"));
    const OctaveLspQuery query = {
        .request = kind,
        .uri = uri,
        .new_name = string_value(member(params, SV_LIT("newName"))),
        .line = int_value(member(pos, SV_LIT("line"))),
        .col = int_value(member(pos, SV_LIT("character"))),
        .include_declaration = !options || (include && include->type == JSON_BOOL && include->boolean),
    };
    Str error = {0};
    JsonValue result = octave_lsp_query_json(document(server, uri), &query, &error);
    if (error.len) {
        rpc_json_reply_error(id, -32803, str_view(&error));
        json_free(&result);
    } else {
        rpc_json_reply(id, result);
    }
    str_free(&error);
}

static void handle_message(void *context, StrView method, const JsonValue *id, const JsonValue *params) {
    Server *server = context;
    if (sv_eq(method, SV_LIT("initialize"))) {
        set_search_path(params);
        rpc_json_reply(id, capabilities());
        return;
    }
    if (sv_eq(method, SV_LIT("shutdown"))) {
        server->shutting_down = true;
        rpc_json_reply(id, (JsonValue){0});
        return;
    }
    if (sv_eq(method, SV_LIT("exit"))) {
        server->exit_code = server->shutting_down ? 0 : 1;
        server->running = false;
        return;
    }
    if (sv_eq(method, SV_LIT("initialized")) || sv_eq(method, SV_LIT("workspace/didChangeConfiguration")) ||
        sv_eq(method, SV_LIT("$/setTrace")) || sv_eq(method, SV_LIT("textDocument/didSave")))
        return;

    const JsonValue *text_document = member(params, SV_LIT("textDocument"));
    const StrView uri = string_value(member(text_document, SV_LIT("uri")));
    if (sv_eq(method, SV_LIT("textDocument/didOpen"))) {
        const StrView text = string_value(member(text_document, SV_LIT("text")));
        const OctaveLspNativeDocument *doc = set_document(server, uri, text);
        publish(uri, octave_lsp_diagnostics_json(doc));
        return;
    }
    if (sv_eq(method, SV_LIT("textDocument/didChange"))) {
        const JsonValue *changes = member(params, SV_LIT("contentChanges"));
        if (changes && changes->type == JSON_ARRAY && changes->len) {
            const JsonValue *last = &changes->items[changes->len - 1];
            set_document(server, uri, string_value(member(last, SV_LIT("text"))));
        }
        publish(uri, octave_lsp_diagnostics_json(document(server, uri)));
        return;
    }
    if (sv_eq(method, SV_LIT("textDocument/didClose"))) {
        OctaveLspNativeDocument *old;
        if (strmap_remove(&server->documents, uri, &old)) free_document(old);
        JsonValue diagnostics = {0};
        json_set_array(&diagnostics);
        publish(uri, diagnostics);
        return;
    }
    if (!id) return;

    OctaveLspRequest kind;
    if (query_kind(method, &kind)) {
        handle_query(server, kind, uri, id, params);
    } else if (sv_eq(method, SV_LIT("completionItem/resolve"))) {
        JsonValue result = {0};
        if (params) json_copy(&result, params);
        rpc_json_reply(id, result);
    } else {
        Str message = {0};
        str_set(&message, SV_LIT("Unsupported method: "));
        str_append(&message, method);
        rpc_json_reply_error(id, -32601, str_view(&message));
        str_free(&message);
    }
}

static void receive(void *context, StrView body) { rpc_json_receive(body, context, handle_message); }
static bool running(void *context) { return ((Server *)context)->running; }

int main(int argc, char **argv) {
    rpc_stdio_set_binary();
    const int cli = octave_lsp_run_cli(argc, argv);
    if (cli >= 0) return cli;
    Server server = {.running = true, .exit_code = 1};
    strmap_init(&server.documents, sizeof(OctaveLspNativeDocument *));
    rpc_stdio_run(&server, running, receive);
    for (size_t i = 0; i < strmap_len(&server.documents); ++i) {
        OctaveLspNativeDocument *const *slot = strmap_value_at(&server.documents, i);
        free_document(*slot);
    }
    strmap_free(&server.documents);
    octave_lsp_set_search_path(NULL, 0);
    return server.exit_code;
}
