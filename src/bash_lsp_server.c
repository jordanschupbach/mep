// Bash LSP transport and document lifecycle. Source is analyzed without execution.
#include "bash_lsp_server.h"

#include "lsp_documents.h"
#include "rpc_json.h"
#include "rpc_stdio.h"

#include <stdlib.h>
#include <stdio.h>
#include <string.h>

typedef struct BashServer {
    LspDocuments documents;
    BashPath path;
    bool running, shutting_down;
    int exit_code;
} BashServer;

static const JsonValue *get(const JsonValue *object, StrView key) {
    return object ? json_object_get(object, key) : NULL;
}

static StrView as_string(const JsonValue *value) {
    return value && value->type == JSON_STRING ? str_view(&value->string) : SV_LIT("");
}

static JsonValue capabilities(void) {
    static const char json[] =
        "{\"capabilities\":{"
        "\"positionEncoding\":\"utf-8\",\"textDocumentSync\":{\"openClose\":true,\"change\":1},"
        "\"completionProvider\":{\"resolveProvider\":false,\"triggerCharacters\":[\"$\",\"{\",\"-\"]},"
        "\"signatureHelpProvider\":{\"triggerCharacters\":[\" \"]},"
        "\"hoverProvider\":true,\"documentSymbolProvider\":true,\"foldingRangeProvider\":true,"
        "\"definitionProvider\":true,\"referencesProvider\":true,\"documentHighlightProvider\":true,"
        "\"renameProvider\":{\"prepareProvider\":true},\"documentFormattingProvider\":true},"
        "\"serverInfo\":{\"name\":\"mep-bash-lsp\",\"version\":\"1\"}}";
    JsonValue result = {0};
    json_parse(sv_make(json, sizeof(json) - 1), &result);
    return result;
}

static void publish(const BashServer *server, StrView uri, bool closed) {
    JsonValue note = {0};
    json_set_string(json_object_set(&note, SV_LIT("uri")), uri);
    JsonValue *diagnostics = json_object_set(&note, SV_LIT("diagnostics"));
    if (closed)
        json_set_array(diagnostics);
    else
        bash_server_diagnostics(lsp_documents_get(&server->documents, uri), diagnostics);
    rpc_json_notify(SV_LIT("textDocument/publishDiagnostics"), note);
}

static void dispatch_request(BashServer *server, StrView method, StrView uri, const JsonValue *id,
                             const JsonValue *params) {
    static const struct {
        const char *method;
        BashServerRequest request;
    } requests[] = {
        {"textDocument/completion", BASH_SERVER_COMPLETION},
        {"textDocument/hover", BASH_SERVER_HOVER},
        {"textDocument/documentSymbol", BASH_SERVER_SYMBOLS},
        {"textDocument/foldingRange", BASH_SERVER_FOLDS},
        {"textDocument/definition", BASH_SERVER_DEFINITION},
        {"textDocument/references", BASH_SERVER_REFERENCES},
        {"textDocument/documentHighlight", BASH_SERVER_HIGHLIGHTS},
        {"textDocument/signatureHelp", BASH_SERVER_SIGNATURE},
        {"textDocument/prepareRename", BASH_SERVER_PREPARE_RENAME},
        {"textDocument/rename", BASH_SERVER_RENAME},
        {"textDocument/formatting", BASH_SERVER_FORMATTING},
    };
    for (size_t i = 0; i < sizeof(requests) / sizeof(requests[0]); ++i) {
        if (!sv_eq_cstr(method, requests[i].method)) continue;
        JsonValue result = {0};
        Str error = STR_INIT;
        bash_server_analyze(&server->path, requests[i].request, lsp_documents_get(&server->documents, uri), params,
                            &result, &error);
        if (error.len) {
            rpc_json_reply_error(id, -32803, str_view(&error));
            json_free(&result);
        } else {
            rpc_json_reply(id, result);
        }
        str_free(&error);
        return;
    }
    Str error = str_from(SV_LIT("Unsupported method: "));
    str_append(&error, method);
    rpc_json_reply_error(id, -32601, str_view(&error));
    str_free(&error);
}

static void handle(void *context, StrView method, const JsonValue *id, const JsonValue *params) {
    BashServer *server = context;
    const JsonValue *document = get(params, SV_LIT("textDocument"));
    const StrView uri = as_string(get(document, SV_LIT("uri")));
    if (sv_eq_cstr(method, "initialize")) {
        rpc_json_reply(id, capabilities());
    } else if (sv_eq_cstr(method, "shutdown")) {
        server->shutting_down = true;
        rpc_json_reply(id, (JsonValue){0});
    } else if (sv_eq_cstr(method, "exit")) {
        server->exit_code = server->shutting_down ? 0 : 1;
        server->running = false;
    } else if (sv_eq_cstr(method, "initialized") || sv_eq_cstr(method, "workspace/didChangeConfiguration") ||
               sv_eq_cstr(method, "textDocument/didSave") || sv_eq_cstr(method, "$/setTrace")) {
        return;
    } else if (sv_eq_cstr(method, "textDocument/didOpen")) {
        lsp_documents_set(&server->documents, uri, as_string(get(document, SV_LIT("text"))));
        publish(server, uri, false);
    } else if (sv_eq_cstr(method, "textDocument/didChange")) {
        const JsonValue *changes = get(params, SV_LIT("contentChanges"));
        if (changes && changes->type == JSON_ARRAY && changes->len) {
            lsp_documents_set(&server->documents, uri,
                              as_string(get(&changes->items[changes->len - 1], SV_LIT("text"))));
        }
        publish(server, uri, false);
    } else if (sv_eq_cstr(method, "textDocument/didClose")) {
        lsp_documents_remove(&server->documents, uri);
        publish(server, uri, true);
    } else if (id && sv_eq_cstr(method, "completionItem/resolve")) {
        JsonValue result = {0};
        if (params) json_copy(&result, params);
        rpc_json_reply(id, result);
    } else if (id) {
        dispatch_request(server, method, uri, id, params);
    }
}

static void receive(void *context, StrView body) {
    rpc_json_receive(body, context, handle);
}
static bool running(void *context) {
    return ((const BashServer *)context)->running;
}

static void read_text(FILE *stream, Str *text) {
    char chunk[4096];
    size_t count;
    while ((count = fread(chunk, 1, sizeof(chunk), stream)) != 0)
        str_append_n(text, chunk, count);
}

static int lint(int count, char **paths) {
    bool failed = false, unreadable = false;
    for (int i = 0; i < (count ? count : 1); ++i) {
        const char *path = count ? paths[i] : "-";
        const bool standard_input = strcmp(path, "-") == 0;
        FILE *stream = standard_input ? stdin : fopen(path, "rb");
        if (!stream) {
            fprintf(stderr, "mep-bash-lsp: cannot read %s\n", path);
            unreadable = true;
            continue;
        }
        Str text = STR_INIT;
        read_text(stream, &text);
        if (!standard_input) fclose(stream);
        StrList lines = lsp_document_lines(str_view(&text));
        str_free(&text);
        if (bash_server_print_lint(path, &lines)) failed = true;
        strlist_free(&lines);
    }
    return unreadable ? 2 : failed ? 1 : 0;
}

int main(int argc, char **argv) {
    rpc_stdio_set_binary();
    if (argc > 1) {
        const char *arg = argv[1];
        if (strcmp(arg, "--lint") == 0) return lint(argc - 2, argv + 2);
        if (strcmp(arg, "--help") == 0 || strcmp(arg, "-h") == 0) {
            fputs("usage: mep-bash-lsp                 run the language server on stdio\n"
                  "       mep-bash-lsp --lint FILE...  print diagnostics (FILE '-' reads stdin)\n",
                  stdout);
            return 0;
        }
        if (strcmp(arg, "--stdio") != 0) {
            fprintf(stderr, "mep-bash-lsp: unknown argument %s (try --help)\n", arg);
            return 2;
        }
    }
    BashServer server = {.running = true, .exit_code = 1};
    lsp_documents_init(&server.documents);
    const char *path = getenv("PATH");
    if (path) strlist_split(&server.path.dirs, sv_from_cstr(path), ':');
    rpc_stdio_run(&server, running, receive);
    bash_path_free(&server.path);
    lsp_documents_free(&server.documents);
    return server.exit_code;
}
