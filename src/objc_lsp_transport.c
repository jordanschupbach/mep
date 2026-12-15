// mep's Objective-C language server uses Content-Length framing over stdio,
// full text synchronization, and UTF-8 byte positions. The same binary
// handles lint, documentation, outline, formatting, and run commands.
#include "objc_lsp_transport.h"

#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#else
#include <unistd.h>
#endif

#include "rpc_framing.h"
#include "objc_lsp_tools.h"
#include "objc_lsp_server_documents.h"

static void send(JsonValue *message) {
    Str body = STR_INIT, frame = STR_INIT;
    json_dump(&body, message);
    rpc_frame_message(&frame, str_view(&body));
    fwrite(str_cstr(&frame), 1, frame.len, stdout);
    fflush(stdout);
    str_free(&frame);
    str_free(&body);
    json_free(message);
}

static JsonValue envelope(void) {
    JsonValue message = {0};
    json_set_string(json_object_set(&message, SV_LIT("jsonrpc")), SV_LIT("2.0"));
    return message;
}

void objc_server_reply(JsonValue *id, JsonValue *result) {
    JsonValue message = envelope();
    json_object_append(&message, SV_LIT("id"), id);
    json_object_append(&message, SV_LIT("result"), result);
    send(&message);
}

void objc_server_reply_error(JsonValue *id, int code, StrView text) {
    JsonValue message = envelope();
    json_object_append(&message, SV_LIT("id"), id);
    JsonValue *error = json_object_set(&message, SV_LIT("error"));
    json_set_number(json_object_set(error, SV_LIT("code")), code);
    json_set_string(json_object_set(error, SV_LIT("message")), text);
    send(&message);
}

void objc_server_notify(StrView method, JsonValue *params) {
    JsonValue message = envelope();
    json_set_string(json_object_set(&message, SV_LIT("method")), method);
    json_object_append(&message, SV_LIT("params"), params);
    send(&message);
}

typedef struct Transport {
    ObjcServer *server;
    bool running, shutting_down;
    int exit_code;
} Transport;

static const JsonValue *get(const JsonValue *object, StrView key) {
    static const JsonValue empty = {0};
    const JsonValue *value = object ? json_object_get(object, key) : NULL;
    return value ? value : &empty;
}

static StrView string_field(const JsonValue *object, StrView key) {
    const JsonValue *value = get(object, key);
    return value->type == JSON_STRING ? str_view(&value->string) : (StrView){0};
}

static int coordinate(const JsonValue *position, StrView key) {
    const JsonValue *value = get(position, key);
    if (value->type != JSON_NUMBER) return 0;
    double number = value->number;
    // Keep the previous native result for out-of-range coordinates without an invalid cast.
    if (!(number > (double)INT_MIN - 1 && number < (double)INT_MAX + 1)) return INT_MIN;
    return (int)number;
}

static void push_workspace_uri(StrList *roots, StrView uri) {
    Str path = objc_server_uri_to_path(uri);
    if (path.len) strlist_push(roots, str_view(&path));
    str_free(&path);
}

static ObjcServerRequest read_request(ObjcServerMethod method, const JsonValue *params) {
    const JsonValue *document = get(params, SV_LIT("textDocument"));
    const JsonValue *position = get(params, SV_LIT("position"));
    ObjcServerRequest request = {
        .uri = string_field(document, SV_LIT("uri")),
        .line = coordinate(position, SV_LIT("line")),
        .column = coordinate(position, SV_LIT("character")),
    };
    switch (method) {
    case OBJC_SERVER_INITIALIZE: {
        const JsonValue *folders = get(params, SV_LIT("workspaceFolders"));
        if (folders->type == JSON_ARRAY) {
            for (size_t i = 0; i < folders->len; ++i) {
                push_workspace_uri(&request.workspace_roots, string_field(&folders->items[i], SV_LIT("uri")));
            }
        }
        if (!request.workspace_roots.len) {
            push_workspace_uri(&request.workspace_roots, string_field(params, SV_LIT("rootUri")));
            StrView root = string_field(params, SV_LIT("rootPath"));
            if (!request.workspace_roots.len && root.len) strlist_push(&request.workspace_roots, root);
        }
        break;
    }
    case OBJC_SERVER_OPEN:
        request.text = string_field(document, SV_LIT("text"));
        break;
    case OBJC_SERVER_CHANGE: {
        const JsonValue *changes = get(params, SV_LIT("contentChanges"));
        if (changes->type == JSON_ARRAY && changes->len) {
            request.has_change = true;
            request.text = string_field(&changes->items[changes->len - 1], SV_LIT("text"));
        }
        break;
    }
    case OBJC_SERVER_REFERENCES: {
        const JsonValue *context = json_object_get(params, SV_LIT("context"));
        const JsonValue *include = get(context, SV_LIT("includeDeclaration"));
        request.include_declaration = !context || (include->type == JSON_BOOL && include->boolean);
        break;
    }
    case OBJC_SERVER_RENAME:
        request.new_name = string_field(params, SV_LIT("newName"));
        break;
    default:
        break;
    }
    return request;
}

static void capabilities(JsonValue *result) {
    JsonValue *caps = json_object_set(result, SV_LIT("capabilities"));
    json_set_string(json_object_set(caps, SV_LIT("positionEncoding")), SV_LIT("utf-8"));
    JsonValue *sync = json_object_set(caps, SV_LIT("textDocumentSync"));
    json_set_bool(json_object_set(sync, SV_LIT("openClose")), true);
    json_set_number(json_object_set(sync, SV_LIT("change")), 1);
    json_set_bool(json_object_set(sync, SV_LIT("save")), true);

    JsonValue *completion = json_object_set(caps, SV_LIT("completionProvider"));
    json_set_bool(json_object_set(completion, SV_LIT("resolveProvider")), false);
    json_set_string(json_array_push(json_object_set(completion, SV_LIT("triggerCharacters"))), SV_LIT("."));

    JsonValue *signature = json_object_set(caps, SV_LIT("signatureHelpProvider"));
    JsonValue *triggers = json_object_set(signature, SV_LIT("triggerCharacters"));
    json_set_string(json_array_push(triggers), SV_LIT("("));
    json_set_string(json_array_push(triggers), SV_LIT(","));

    static const char *const providers[] = {
        "hoverProvider", "documentSymbolProvider", "foldingRangeProvider",
        "definitionProvider", "referencesProvider", "documentHighlightProvider",
    };
    for (size_t i = 0; i < sizeof(providers) / sizeof(*providers); ++i)
        json_set_bool(json_object_set(caps, sv_from_cstr(providers[i])), true);
    JsonValue *rename = json_object_set(caps, SV_LIT("renameProvider"));
    json_set_bool(json_object_set(rename, SV_LIT("prepareProvider")), true);
    json_set_bool(json_object_set(caps, SV_LIT("documentFormattingProvider")), objc_can_format());

    JsonValue *info = json_object_set(result, SV_LIT("serverInfo"));
    json_set_string(json_object_set(info, SV_LIT("name")), SV_LIT("mep-objc-lsp"));
    json_set_string(json_object_set(info, SV_LIT("version")), SV_LIT("1"));
}

static void dispatch(Transport *transport, const JsonValue *message) {
    static const struct {
        const char *name;
        ObjcServerMethod method;
        bool notification;
    } methods[] = {
        {"initialize", OBJC_SERVER_INITIALIZE, false},
        {"textDocument/didOpen", OBJC_SERVER_OPEN, true},
        {"textDocument/didSave", OBJC_SERVER_SAVE, true},
        {"textDocument/didChange", OBJC_SERVER_CHANGE, true},
        {"textDocument/didClose", OBJC_SERVER_CLOSE, true},
        {"textDocument/completion", OBJC_SERVER_COMPLETION, false},
        {"textDocument/hover", OBJC_SERVER_HOVER, false},
        {"textDocument/documentSymbol", OBJC_SERVER_SYMBOLS, false},
        {"textDocument/foldingRange", OBJC_SERVER_FOLDS, false},
        {"textDocument/definition", OBJC_SERVER_DEFINITION, false},
        {"textDocument/references", OBJC_SERVER_REFERENCES, false},
        {"textDocument/documentHighlight", OBJC_SERVER_HIGHLIGHTS, false},
        {"textDocument/signatureHelp", OBJC_SERVER_SIGNATURE, false},
        {"textDocument/prepareRename", OBJC_SERVER_PREPARE_RENAME, false},
        {"textDocument/rename", OBJC_SERVER_RENAME, false},
        {"textDocument/formatting", OBJC_SERVER_FORMAT, false},
    };
    const JsonValue *method_value = get(message, SV_LIT("method"));
    const StrView method = method_value->type == JSON_STRING ? str_view(&method_value->string) : SV_LIT("");
    const JsonValue *params = get(message, SV_LIT("params"));
    const bool request = json_object_get(message, SV_LIT("id")) != NULL;

    if (sv_eq_cstr(method, "exit")) {
        transport->exit_code = transport->shutting_down ? 0 : 1;
        transport->running = false;
        return;
    }
    if (sv_eq_cstr(method, "shutdown")) {
        transport->shutting_down = true;
        JsonValue id = {0}, result = {0};
        json_copy(&id, get(message, SV_LIT("id")));
        objc_server_reply(&id, &result);
        return;
    }
    if (sv_eq_cstr(method, "initialized") || sv_eq_cstr(method, "workspace/didChangeConfiguration") ||
        sv_eq_cstr(method, "$/setTrace")) return;

    for (size_t i = 0; i < sizeof(methods) / sizeof(*methods); ++i) {
        if (!sv_eq_cstr(method, methods[i].name)) continue;
        if (!methods[i].notification && methods[i].method != OBJC_SERVER_INITIALIZE && !request) return;
        JsonValue result = {0};
        Str error = STR_INIT;
        ObjcServerRequest input = read_request(methods[i].method, params);
        objc_server_handle(transport->server, methods[i].method, &input, &result, &error);
        strlist_free(&input.workspace_roots);
        if (methods[i].method == OBJC_SERVER_INITIALIZE) capabilities(&result);
        if (!methods[i].notification) {
            JsonValue id = {0};
            json_copy(&id, get(message, SV_LIT("id")));
            if (error.len) objc_server_reply_error(&id, -32803, str_view(&error));
            else objc_server_reply(&id, &result);
        }
        json_free(&result);
        str_free(&error);
        return;
    }
    if (!request) return;
    JsonValue id = {0};
    json_copy(&id, get(message, SV_LIT("id")));
    if (sv_eq_cstr(method, "completionItem/resolve")) {
        JsonValue result = {0};
        json_copy(&result, params);
        objc_server_reply(&id, &result);
    } else {
        Str text = str_from_cstr("Unsupported method: ");
        str_append(&text, method);
        objc_server_reply_error(&id, -32601, str_view(&text));
        str_free(&text);
    }
}

static void on_message(void *context, StrView body) {
    JsonValue message = {0};
    if (json_parse(body, &message)) dispatch(context, &message);
    json_free(&message);
}

static int serve(void) {
    Transport transport = {.server = objc_server_create(), .running = true, .exit_code = 1};
    Str buffer = STR_INIT;
    char chunk[4096];
    while (transport.running) {
#ifdef _WIN32
        const int count = _read(_fileno(stdin), chunk, (unsigned int)sizeof(chunk));
#else
        const ssize_t count = read(STDIN_FILENO, chunk, sizeof(chunk));
        if (count < 0 && errno == EINTR) continue;
#endif
        if (count <= 0) break;
        str_append_n(&buffer, chunk, (size_t)count);
        if (!rpc_pump_frames(&buffer, on_message, &transport)) break;
    }
    str_free(&buffer);
    objc_server_free(transport.server);
    return transport.exit_code;
}

static void usage(void) {
    puts("usage: mep-objc-lsp                  run the language server on stdio\n"
         "       mep-objc-lsp --lint FILE...   print diagnostics (FILE '-' reads stdin)\n"
         "       mep-objc-lsp --doc NAME [FILE] [--dir DIR] [--file FILE]...  NAME's doc comment as Markdown\n"
         "       mep-objc-lsp --outline FILE   the file's declarations (depth kind name line signature summary)\n"
         "       mep-objc-lsp --format FILE...  the files through clang-format\n"
         "       mep-objc-lsp --run FILE [ARGS...]  compile FILE with clang and run it\n"
         "       mep-objc-lsp --run-command FILE  print the command --run uses");
}

int main(int argc, char **argv) {
#ifdef _WIN32
    _setmode(_fileno(stdout), _O_BINARY);
    _setmode(_fileno(stdin), _O_BINARY);
#endif
    if (argc < 2 || strcmp(argv[1], "--stdio") == 0) return serve();
    const char *option = argv[1];
    if (strcmp(option, "--help") == 0 || strcmp(option, "-h") == 0) {
        usage();
        return 0;
    }
    static const struct {
        const char *name;
        ObjcCliMode mode;
    } modes[] = {
        {"--lint", OBJC_CLI_LINT}, {"--doc", OBJC_CLI_DOC}, {"--outline", OBJC_CLI_OUTLINE},
        {"--format", OBJC_CLI_FORMAT}, {"--run", OBJC_CLI_RUN}, {"--run-command", OBJC_CLI_RUN_COMMAND},
    };
    for (size_t i = 0; i < sizeof(modes) / sizeof(*modes); ++i) {
        if (strcmp(option, modes[i].name) == 0) return objc_server_cli(modes[i].mode, argc - 2, argv + 2);
    }
    fprintf(stderr, "mep-objc-lsp: unknown argument %s (try --help)\n", option);
    return 2;
}
