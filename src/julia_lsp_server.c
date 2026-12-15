// Julia LSP and command-line lint transport. The analysis adapter exposes
// document and result data to this C server.

#include "julia_lsp_wire.h"
#include "julia_lsp_responses.h"

#include <limits.h>
#include <stdio.h>
#include <string.h>

#include "base/fs.h"
#include "base/map.h"
#include "julia_lsp_diagnostics.h"
#include "lsp_uri.h"
#include "rpc_json.h"
#include "rpc_stdio.h"

typedef struct Server {
    StrMap docs;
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

static void set_document(Server *server, StrView uri, StrView text) {
    Str path = {0};
    if (sv_starts_with(uri, SV_LIT("file://"))) path = lsp_uri_to_path(uri);
    JuliaWireDocument *document = julia_wire_open(text, str_view(&path));
    str_free(&path);
    JuliaWireDocument **slot = strmap_put(&server->docs, uri, NULL);
    julia_wire_close(*slot);
    *slot = document;
}

static const JuliaWireDocument *document(Server *server, StrView uri) {
    JuliaWireDocument **slot = strmap_get(&server->docs, uri);
    if (!slot) {
        set_document(server, uri, SV_LIT(""));
        slot = strmap_get(&server->docs, uri);
    }
    return *slot;
}

static void publish(StrView uri, JsonValue diagnostics) {
    JsonValue params = {0};
    json_set_string(json_object_set(&params, SV_LIT("uri")), uri);
    *json_object_set(&params, SV_LIT("diagnostics")) = diagnostics;
    rpc_json_notify(SV_LIT("textDocument/publishDiagnostics"), params);
}

static void publish_document(Server *server, StrView uri) {
    JuliaWireResult diagnostics = {0};
    arena_init(&diagnostics.arena);
    julia_wire_diagnostics(document(server, uri), &diagnostics);
    publish(uri, julia_lsp_diagnostics_json(&diagnostics));
    arena_free(&diagnostics.arena);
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
        "\"serverInfo\":{\"name\":\"mep-julia-lsp\",\"version\":\"1\"}}";
    JsonValue value = {0};
    json_parse(sv_from_cstr(text), &value);
    return value;
}

static bool query_method(StrView name, JuliaWireMethod *method) {
    static const struct { const char *name; JuliaWireMethod method; } methods[] = {
        {"textDocument/completion", JULIA_WIRE_COMPLETION},
        {"textDocument/hover", JULIA_WIRE_HOVER},
        {"textDocument/documentSymbol", JULIA_WIRE_SYMBOLS},
        {"textDocument/foldingRange", JULIA_WIRE_FOLDS},
        {"textDocument/definition", JULIA_WIRE_DEFINITION},
        {"textDocument/references", JULIA_WIRE_REFERENCES},
        {"textDocument/documentHighlight", JULIA_WIRE_HIGHLIGHTS},
        {"textDocument/signatureHelp", JULIA_WIRE_SIGNATURE},
        {"textDocument/prepareRename", JULIA_WIRE_PREPARE_RENAME},
        {"textDocument/rename", JULIA_WIRE_RENAME},
        {"textDocument/formatting", JULIA_WIRE_FORMAT},
        {"textDocument/rangeFormatting", JULIA_WIRE_FORMAT},
    };
    for (size_t i = 0; i < sizeof(methods) / sizeof(methods[0]); ++i) {
        if (!sv_eq_cstr(name, methods[i].name)) continue;
        *method = methods[i].method;
        return true;
    }
    return false;
}

static void handle(void *context, StrView method, const JsonValue *id, const JsonValue *params) {
    Server *server = context;
    if (sv_eq(method, SV_LIT("initialize"))) {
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
        sv_eq(method, SV_LIT("$/setTrace")) || sv_eq(method, SV_LIT("textDocument/didSave"))) return;

    const JsonValue *text_document = member(params, SV_LIT("textDocument"));
    StrView uri = string_value(member(text_document, SV_LIT("uri")));
    if (sv_eq(method, SV_LIT("textDocument/didOpen"))) {
        set_document(server, uri, string_value(member(text_document, SV_LIT("text"))));
        publish_document(server, uri);
        return;
    }
    if (sv_eq(method, SV_LIT("textDocument/didChange"))) {
        const JsonValue *changes = member(params, SV_LIT("contentChanges"));
        if (changes && changes->type == JSON_ARRAY && changes->len) {
            const JsonValue *last = &changes->items[changes->len - 1];
            set_document(server, uri, string_value(member(last, SV_LIT("text"))));
        }
        publish_document(server, uri);
        return;
    }
    if (sv_eq(method, SV_LIT("textDocument/didClose"))) {
        JuliaWireDocument *old;
        if (strmap_remove(&server->docs, uri, &old)) julia_wire_close(old);
        JsonValue empty = {0};
        json_set_array(&empty);
        publish(uri, empty);
        return;
    }
    if (!id) return;

    JuliaWireMethod kind;
    if (query_method(method, &kind)) {
        const JsonValue *pos = member(params, SV_LIT("position"));
        const JsonValue *options = member(params, SV_LIT("context"));
        const JsonValue *include = member(options, SV_LIT("includeDeclaration"));
        JuliaWireQuery query = {
            .method = kind,
            .uri = uri,
            .new_name = string_value(member(params, SV_LIT("newName"))),
            .line = int_value(member(pos, SV_LIT("line"))),
            .column = int_value(member(pos, SV_LIT("character"))),
            .include_declaration = !options || (include && include->type == JSON_BOOL && include->boolean),
        };
        JuliaWireResult result = {0};
        arena_init(&result.arena);
        julia_wire_query(document(server, uri), &query, &result);
        if (result.error.len) rpc_json_reply_error(id, -32803, result.error);
        else rpc_json_reply(id, julia_lsp_result_json(&query, &result));
        arena_free(&result.arena);
    } else if (sv_eq(method, SV_LIT("completionItem/resolve"))) {
        JsonValue copy = {0};
        if (params) json_copy(&copy, params);
        rpc_json_reply(id, copy);
    } else {
        Str message = str_from_cstr("Unsupported method: ");
        str_append(&message, method);
        rpc_json_reply_error(id, -32601, str_view(&message));
        str_free(&message);
    }
}

static void receive(void *context, StrView body) { rpc_json_receive(body, context, handle); }

static bool running(void *context) { return ((Server *)context)->running; }

static void read_stdin(Str *out) {
    char buffer[4096];
    for (;;) {
        size_t count = fread(buffer, 1, sizeof(buffer), stdin);
        if (!count) return;
        str_append_n(out, buffer, count);
    }
}

static int lint(int argc, char **argv) {
    bool failed = false, unreadable = false;
    Str input = {0}, output = {0};
    for (int i = 0; i < argc || (argc == 0 && i == 0); ++i) {
        const char *path = argc ? argv[i] : "-";
        str_clear(&input);
        if (!strcmp(path, "-")) read_stdin(&input);
        else if (!fs_read_file(path, &input)) {
            fprintf(stderr, "mep-julia-lsp: cannot read %s\n", path);
            unreadable = true;
            continue;
        }
        JuliaWireDocument *document = julia_wire_open(str_view(&input), SV_LIT(""));
        JuliaWireResult diagnostics = {0};
        arena_init(&diagnostics.arena);
        julia_wire_diagnostics(document, &diagnostics);
        for (size_t j = 0; j < diagnostics.count; ++j) {
            const JuliaWireDiagnostic *diag = &diagnostics.data.diagnostics[j];
            const char *severity = diag->severity == 1 ? "error" : diag->severity == 2 ? "warning" :
                                   diag->severity == 3 ? "information" : "hint";
            str_appendf(&output, "%s:%d:%d: %s: ", path, diag->range.line + 1, diag->range.column + 1, severity);
            str_append(&output, diag->message);
            str_append_cstr(&output, " [");
            str_append(&output, diag->code);
            str_push(&output, ']');
            puts(str_cstr(&output));
            str_clear(&output);
            if (diag->severity == 1 || diag->severity == 2) failed = true;
        }
        arena_free(&diagnostics.arena);
        julia_wire_close(document);
    }
    str_free(&input);
    str_free(&output);
    return unreadable ? 2 : failed ? 1 : 0;
}

static int julia_check(int argc, char **argv) {
    Str input = {0};
    int status = 0;
    for (int i = 0; i < argc; ++i) {
        if (!fs_read_file(argv[i], &input)) {
            fprintf(stderr, "mep-julia-lsp: cannot read %s\n", argv[i]);
            status = 2;
            break;
        }
        Str message = julia_lsp_first_syntax_error(str_view(&input));
        if (message.len) {
            if (argc > 1) printf("%s\t", argv[i]);
            puts(str_cstr(&message));
            status = 1;
        }
        str_free(&message);
    }
    str_free(&input);
    return status;
}

int main(int argc, char **argv) {
    rpc_stdio_set_binary();
    if (argc > 1) {
        const char *first = argv[1];
        if (!strcmp(first, "--lint")) return lint(argc - 2, argv + 2);
        if (!strcmp(first, "--julia-check")) return julia_check(argc - 2, argv + 2);
        if (!strcmp(first, "--help") || !strcmp(first, "-h")) {
            puts("usage: mep-julia-lsp                  run the language server on stdio\n"
                 "       mep-julia-lsp --lint FILE...   print diagnostics (FILE '-' reads stdin)\n"
                 "       mep-julia-lsp --julia-check FILE...  the first syntax error, as Julia reports it");
            return 0;
        }
        if (strcmp(first, "--stdio")) {
            fprintf(stderr, "mep-julia-lsp: unknown argument %s (try --help)\n", first);
            return 2;
        }
    }
    Server server = {.running = true, .exit_code = 1};
    strmap_init(&server.docs, sizeof(JuliaWireDocument *));
    rpc_stdio_run(&server, running, receive);
    for (size_t i = 0; i < strmap_len(&server.docs); ++i)
        julia_wire_close(*(JuliaWireDocument **)strmap_value_at(&server.docs, i));
    strmap_free(&server.docs);
    return server.exit_code;
}
