#include "tcl_lsp_wire.h"

#include "base/map.h"
#include "rpc_json.h"
#include "rpc_stdio.h"

#include <limits.h>
#include <stdio.h>
#include <string.h>

TclLspMethod tcl_lsp_method(StrView method) {
    static const struct { const char *name; TclLspMethod kind; } methods[] = {
        {"initialize", TCL_LSP_INITIALIZE},
        {"shutdown", TCL_LSP_SHUTDOWN},
        {"exit", TCL_LSP_EXIT},
        {"initialized", TCL_LSP_IGNORE},
        {"workspace/didChangeConfiguration", TCL_LSP_IGNORE},
        {"$/setTrace", TCL_LSP_IGNORE},
        {"textDocument/didSave", TCL_LSP_IGNORE},
        {"textDocument/didOpen", TCL_LSP_OPEN},
        {"textDocument/didChange", TCL_LSP_CHANGE},
        {"textDocument/didClose", TCL_LSP_CLOSE},
        {"textDocument/completion", TCL_LSP_COMPLETION},
        {"textDocument/hover", TCL_LSP_HOVER},
        {"textDocument/documentSymbol", TCL_LSP_SYMBOLS},
        {"textDocument/foldingRange", TCL_LSP_FOLDS},
        {"textDocument/definition", TCL_LSP_DEFINITION},
        {"textDocument/references", TCL_LSP_REFERENCES},
        {"textDocument/documentHighlight", TCL_LSP_HIGHLIGHTS},
        {"textDocument/signatureHelp", TCL_LSP_SIGNATURE},
        {"textDocument/prepareRename", TCL_LSP_PREPARE_RENAME},
        {"textDocument/rename", TCL_LSP_RENAME},
        {"textDocument/formatting", TCL_LSP_FORMAT},
        {"textDocument/rangeFormatting", TCL_LSP_FORMAT},
        {"completionItem/resolve", TCL_LSP_RESOLVE},
    };
    for (size_t i = 0; i < sizeof(methods) / sizeof(methods[0]); ++i)
        if (sv_eq_cstr(method, methods[i].name)) return methods[i].kind;
    return TCL_LSP_UNKNOWN;
}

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

static int int_value(const JsonValue *value) {
    if (!value || value->type != JSON_NUMBER || !(value->number >= INT_MIN && value->number <= INT_MAX))
        return 0;
    return (int)value->number;
}

void tcl_lsp_wire_split_lines(StrView source, StrList *lines) {
    size_t start = 0;
    for (size_t i = 0; i < source.len; ++i) {
        if (source.ptr[i] != '\n') continue;
        size_t end = i;
        if (end > start && source.ptr[end - 1] == '\r') --end;
        strlist_push(lines, sv_make(source.ptr + start, end - start));
        start = i + 1;
    }
    size_t end = source.len;
    if (end > start && source.ptr[end - 1] == '\r') --end;
    strlist_push(lines, end > start ? sv_make(source.ptr + start, end - start) : (StrView){0});
}

static JsonValue capabilities(void) {
    static const char text[] =
        "{\"capabilities\":{\"positionEncoding\":\"utf-8\","
        "\"textDocumentSync\":{\"openClose\":true,\"change\":1,\"save\":false},"
        "\"completionProvider\":{\"resolveProvider\":false,\"triggerCharacters\":[\".\"]},"
        "\"signatureHelpProvider\":{\"triggerCharacters\":[\"(\",\",\"]},"
        "\"hoverProvider\":true,\"documentSymbolProvider\":true,\"foldingRangeProvider\":true,"
        "\"definitionProvider\":true,\"referencesProvider\":true,\"documentHighlightProvider\":true,"
        "\"renameProvider\":{\"prepareProvider\":true},\"documentFormattingProvider\":true,"
        "\"documentRangeFormattingProvider\":true},\"serverInfo\":{\"name\":\"mep-tcl-lsp\",\"version\":\"1\"}}";
    JsonValue result = {0};
    json_parse(sv_from_cstr(text), &result);
    return result;
}

static TclLspWireDocument *set_document(Server *server, StrView uri, StrView text) {
    TclLspWireDocument *doc = tcl_lsp_wire_document_new(uri, text);
    TclLspWireDocument **slot = strmap_put(&server->docs, uri, NULL);
    tcl_lsp_wire_document_free(*slot);
    *slot = doc;
    return doc;
}

static const TclLspWireDocument *document(Server *server, StrView uri) {
    TclLspWireDocument *const *slot = strmap_get(&server->docs, uri);
    return slot ? *slot : set_document(server, uri, (StrView){0});
}

static void publish(StrView uri, const TclLspWireDocument *doc) {
    JsonValue note = {0};
    json_set_string(json_object_set(&note, SV_LIT("uri")), uri);
    JsonValue *diagnostics = json_object_set(&note, SV_LIT("diagnostics"));
    if (doc) *diagnostics = tcl_lsp_wire_diagnostics(doc);
    else json_set_array(diagnostics);
    rpc_json_notify(SV_LIT("textDocument/publishDiagnostics"), note);
}

static void query(Server *server, StrView uri, StrView method, TclLspMethod kind,
                  const JsonValue *id, const JsonValue *params) {
    Str error = {0};
    if (kind == TCL_LSP_RESOLVE) {
        JsonValue result = {0};
        if (params) json_copy(&result, params);
        rpc_json_reply(id, result);
    } else if (kind == TCL_LSP_UNKNOWN) {
        str_append_cstr(&error, "Unsupported method: ");
        str_append(&error, method);
        rpc_json_reply_error(id, -32601, str_view(&error));
    } else {
        const JsonValue *position = member(params, "position");
        const JsonValue *context = member(params, "context");
        const JsonValue *include = member(context, "includeDeclaration");
        const TclWireQuery input = {
            .uri = uri,
            .new_name = string_value(member(params, "newName")),
            .line = int_value(member(position, "line")),
            .col = int_value(member(position, "character")),
            .include_declaration = !context || (include && include->type == JSON_BOOL && include->boolean),
        };
        JsonValue result = tcl_lsp_wire_query(document(server, uri), kind, input, &error);
        if (error.len) {
            rpc_json_reply_error(id, -32803, str_view(&error));
            json_free(&result);
        } else {
            rpc_json_reply(id, result);
        }
    }
    str_free(&error);
}

static void dispatch(void *context, StrView method, const JsonValue *id, const JsonValue *params) {
    Server *server = context;
    const JsonValue *td = member(params, "textDocument");
    const StrView uri = string_value(member(td, "uri"));
    const TclLspMethod kind = tcl_lsp_method(method);
    switch (kind) {
    case TCL_LSP_INITIALIZE:
        tcl_lsp_wire_initialize(params);
        rpc_json_reply(id, capabilities());
        break;
    case TCL_LSP_SHUTDOWN:
        server->shutting_down = true;
        rpc_json_reply(id, (JsonValue){0});
        break;
    case TCL_LSP_EXIT:
        server->exit_code = server->shutting_down ? 0 : 1;
        server->running = false;
        break;
    case TCL_LSP_IGNORE:
        break;
    case TCL_LSP_OPEN:
        publish(uri, set_document(server, uri, string_value(member(td, "text"))));
        break;
    case TCL_LSP_CHANGE: {
        const JsonValue *changes = member(params, "contentChanges");
        if (changes && changes->type == JSON_ARRAY && changes->len) {
            const JsonValue *last = &changes->items[changes->len - 1];
            set_document(server, uri, string_value(member(last, "text")));
        }
        publish(uri, document(server, uri));
        break;
    }
    case TCL_LSP_CLOSE: {
        TclLspWireDocument *doc = NULL;
        if (strmap_remove(&server->docs, uri, &doc)) tcl_lsp_wire_document_free(doc);
        publish(uri, NULL);
        break;
    }
    default:
        if (id) query(server, uri, method, kind, id, params);
        break;
    }
}

static bool running(void *context) {
    return ((const Server *)context)->running;
}

static void handle(void *context, StrView body) {
    rpc_json_receive(body, context, dispatch);
}

int main(int argc, char **argv) {
    rpc_stdio_set_binary();
    if (argc > 1) {
        const char *first = argv[1];
        const int count = argc - 2;
        char **rest = argv + 2;
        if (!strcmp(first, "--lint")) return tcl_lsp_cli_lint(count, rest);
        if (!strcmp(first, "--exercise")) return tcl_lsp_cli_exercise(count, rest);
        if (!strcmp(first, "--parse-report") && count == 1)
            return tcl_lsp_cli_parse_report(rest[0]);
        if (!strcmp(first, "--doc")) return tcl_lsp_cli_doc(count, rest);
        if (!strcmp(first, "--help") || !strcmp(first, "-h")) {
            printf("usage: mep-tcl-lsp                  run the language server on stdio\n"
                   "       mep-tcl-lsp --lint FILE...   print diagnostics (FILE '-' reads stdin)\n"
                   "       mep-tcl-lsp --doc NAME [-L DIR]... [--file FILE]...\n"
                   "                                    a proc's doc comment, or a built-in's manual text\n");
            return 0;
        }
        if (strcmp(first, "--stdio")) {
            fprintf(stderr, "mep-tcl-lsp: unknown argument %s (try --help)\n", first);
            return 2;
        }
    }
    Server server = {.running = true, .exit_code = 1};
    strmap_init(&server.docs, sizeof(TclLspWireDocument *));
    rpc_stdio_run(&server, running, handle);
    for (size_t i = 0; i < strmap_len(&server.docs); ++i)
        tcl_lsp_wire_document_free(*(TclLspWireDocument **)strmap_value_at(&server.docs, i));
    strmap_free(&server.docs);
    return server.exit_code;
}
