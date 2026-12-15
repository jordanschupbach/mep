#include "fortran_lsp_server_bridge.h"

#include "base/map.h"
#include "fortran_lsp_format.h"
#include "fortran_lsp_wire_results.h"
#include "fortran_parse_tokens.h"
#include "rpc_json.h"
#include "rpc_stdio.h"

#include <ctype.h>
#include <limits.h>

typedef struct FortranWire {
    const FortranLspWireOps *ops;
    void *context;
    bool running, shutdown;
    int exit_code;
    StrMap documents;
} FortranWire;

typedef struct FortranWireDocument {
    Str path;
    StrList lines;
    void *analysis;
} FortranWireDocument;

static void free_document(FortranWire *wire, FortranWireDocument *document) {
    if (document->analysis) wire->ops->release(document->analysis);
    strlist_free(&document->lines);
    str_free(&document->path);
}

static FortranWireDocument *set_document(FortranWire *wire, StrView uri, StrView text) {
    FortranWireDocument *slot = strmap_put(&wire->documents, uri, NULL);
    FortranWireDocument next = {0};
    next.path = fortran_lsp_path_of_uri(uri);
    next.lines = fortran_source_lines(text);
    next.analysis = wire->ops->analyze(wire->context, str_view(&next.path), &next.lines);
    free_document(wire, slot);
    *slot = next;
    return slot;
}

static FortranWireDocument *document_for(FortranWire *wire, StrView uri) {
    FortranWireDocument *doc = strmap_get(&wire->documents, uri);
    return doc ? doc : set_document(wire, uri, SV_LIT(""));
}

static void refresh_document(FortranWire *wire, FortranWireDocument *doc) {
    if (!wire->ops->stale(wire->context, doc->analysis)) return;
    void *next = wire->ops->analyze(wire->context, str_view(&doc->path), &doc->lines);
    wire->ops->release(doc->analysis);
    doc->analysis = next;
}

static const JsonValue *get(const JsonValue *object, StrView key) {
    return object ? json_object_get(object, key) : NULL;
}

static StrView string_value(const JsonValue *value) {
    return value && value->type == JSON_STRING ? str_view(&value->string) : SV_LIT("");
}

static int integer_value(const JsonValue *value) {
    if (!value || value->type != JSON_NUMBER || !(value->number >= INT_MIN && value->number <= INT_MAX)) return 0;
    return (int)value->number;
}

static FortranLspRequestParams request_params(const JsonValue *params, StrView uri) {
    const JsonValue *position = get(params, SV_LIT("position"));
    const JsonValue *context = get(params, SV_LIT("context"));
    const JsonValue *include = get(context, SV_LIT("includeDeclaration"));
    return (FortranLspRequestParams){
        .uri = uri,
        .new_name = string_value(get(params, SV_LIT("newName"))),
        .line = integer_value(get(position, SV_LIT("line"))),
        .column = integer_value(get(position, SV_LIT("character"))),
        .include_declaration = !context || (include && include->type == JSON_BOOL && include->boolean)
    };
}

static JsonValue capabilities(void) {
    const StrView text = SV_LIT(
        "{\"capabilities\":{\"positionEncoding\":\"utf-8\","
        "\"textDocumentSync\":{\"openClose\":true,\"change\":1,\"save\":false},"
        "\"completionProvider\":{\"resolveProvider\":false,\"triggerCharacters\":[\".\"]},"
        "\"signatureHelpProvider\":{\"triggerCharacters\":[\"(\",\",\"]},"
        "\"hoverProvider\":true,\"documentSymbolProvider\":true,\"foldingRangeProvider\":true,"
        "\"definitionProvider\":true,\"referencesProvider\":true,\"documentHighlightProvider\":true,"
        "\"renameProvider\":{\"prepareProvider\":true},\"documentFormattingProvider\":true,"
        "\"documentRangeFormattingProvider\":true},\"serverInfo\":{\"name\":\"mep-fortran-lsp\",\"version\":\"1\"}}");
    JsonValue result = {0};
    json_parse(text, &result);
    return result;
}

static void publish_diagnostics(StrView uri, JsonValue diagnostics) {
    JsonValue note = {0};
    json_set_string(json_object_set(&note, SV_LIT("uri")), uri);
    *json_object_set(&note, SV_LIT("diagnostics")) = diagnostics;
    rpc_json_notify(SV_LIT("textDocument/publishDiagnostics"), note);
}

static bool find_request(StrView method, FortranLspRequest *kind) {
    static const struct { const char *method; FortranLspRequest kind; } requests[] = {
        {"textDocument/completion", FORTRAN_LSP_COMPLETION},
        {"textDocument/hover", FORTRAN_LSP_HOVER},
        {"textDocument/documentSymbol", FORTRAN_LSP_SYMBOLS},
        {"textDocument/foldingRange", FORTRAN_LSP_FOLDS},
        {"textDocument/definition", FORTRAN_LSP_DEFINITION},
        {"textDocument/references", FORTRAN_LSP_REFERENCES},
        {"textDocument/documentHighlight", FORTRAN_LSP_HIGHLIGHTS},
        {"textDocument/signatureHelp", FORTRAN_LSP_SIGNATURE},
        {"textDocument/prepareRename", FORTRAN_LSP_PREPARE_RENAME},
        {"textDocument/rename", FORTRAN_LSP_RENAME},
        {"textDocument/formatting", FORTRAN_LSP_FORMAT},
        {"textDocument/rangeFormatting", FORTRAN_LSP_FORMAT},
    };
    for (size_t i = 0; i < sizeof(requests) / sizeof(requests[0]); ++i) {
        if (sv_eq_cstr(method, requests[i].method)) {
            *kind = requests[i].kind;
            return true;
        }
    }
    return false;
}

static void handle(void *context, StrView method, const JsonValue *id, const JsonValue *params) {
    FortranWire *wire = context;
    if (sv_eq(method, SV_LIT("initialize"))) {
        rpc_json_reply(id, capabilities());
        StrView root = string_value(get(params, SV_LIT("rootUri")));
        if (!root.len) root = string_value(get(params, SV_LIT("rootPath")));
        if (root.len) wire->ops->root(wire->context, root);
        return;
    }
    if (sv_eq(method, SV_LIT("shutdown"))) {
        wire->shutdown = true;
        rpc_json_reply(id, (JsonValue){0});
        return;
    }
    if (sv_eq(method, SV_LIT("exit"))) {
        wire->exit_code = wire->shutdown ? 0 : 1;
        wire->running = false;
        return;
    }
    if (sv_eq(method, SV_LIT("initialized")) || sv_eq(method, SV_LIT("workspace/didChangeConfiguration")) ||
        sv_eq(method, SV_LIT("$/setTrace"))) return;

    const JsonValue *document = get(params, SV_LIT("textDocument"));
    const StrView uri = string_value(get(document, SV_LIT("uri")));
    if (sv_eq(method, SV_LIT("textDocument/didSave"))) {
        wire->ops->save(wire->context, uri);
    } else if (sv_eq(method, SV_LIT("textDocument/didOpen"))) {
        const FortranWireDocument *doc = set_document(wire, uri, string_value(get(document, SV_LIT("text"))));
        publish_diagnostics(uri, wire->ops->diagnostics(doc->analysis));
    } else if (sv_eq(method, SV_LIT("textDocument/didChange"))) {
        const JsonValue *changes = get(params, SV_LIT("contentChanges"));
        if (changes && changes->type == JSON_ARRAY && changes->len) {
            const JsonValue *last = &changes->items[changes->len - 1];
            set_document(wire, uri, string_value(get(last, SV_LIT("text"))));
        }
        publish_diagnostics(uri, wire->ops->diagnostics(document_for(wire, uri)->analysis));
    } else if (sv_eq(method, SV_LIT("textDocument/didClose"))) {
        FortranWireDocument doc;
        if (strmap_remove(&wire->documents, uri, &doc)) free_document(wire, &doc);
        Str path = fortran_lsp_path_of_uri(uri);
        wire->ops->close(wire->context, str_view(&path));
        str_free(&path);
        JsonValue empty = {0};
        json_set_array(&empty);
        publish_diagnostics(uri, empty);
    } else if (id) {
        FortranLspRequest kind;
        if (find_request(method, &kind)) {
            Str error = STR_INIT;
            FortranWireDocument *doc = document_for(wire, uri);
            JsonValue result = {0};
            if (kind == FORTRAN_LSP_FORMAT) {
                json_set_array(&result);
                FortranFormatEdit edit;
                if (fortran_lsp_format_edit(&doc->lines, str_view(&doc->path), &edit, &error)) {
                    FortranWireRange range = {edit.start.line, edit.start.col, edit.end.line, edit.end.col};
                    fortran_wire_edit(&result, range, str_view(&edit.text));
                    str_free(&edit.text);
                }
            } else {
                refresh_document(wire, doc);
                const FortranLspRequestParams request = request_params(params, uri);
                result = wire->ops->request(kind, &request, doc->analysis, &error);
            }
            if (error.len) {
                rpc_json_reply_error(id, -32803, str_view(&error));
                json_free(&result);
            } else {
                rpc_json_reply(id, result);
            }
            str_free(&error);
        } else if (sv_eq(method, SV_LIT("completionItem/resolve"))) {
            JsonValue result = {0};
            if (params) json_copy(&result, params);
            rpc_json_reply(id, result);
        } else {
            Str error = str_from(SV_LIT("Unsupported method: "));
            str_append(&error, method);
            rpc_json_reply_error(id, -32601, str_view(&error));
            str_free(&error);
        }
    }
}

static bool running(void *context) { return ((const FortranWire *)context)->running; }

static void receive(void *context, StrView message) { rpc_json_receive(message, context, handle); }

int fortran_lsp_wire_run(const FortranLspWireOps *ops, void *context) {
    FortranWire wire = {.ops = ops, .context = context, .running = true, .exit_code = 1};
    strmap_init(&wire.documents, sizeof(FortranWireDocument));
    rpc_stdio_run(&wire, running, receive);
    for (size_t i = 0; i < strmap_len(&wire.documents); ++i) {
        free_document(&wire, strmap_value_at(&wire.documents, i));
    }
    strmap_free(&wire.documents);
    return wire.exit_code;
}

static int hex_value(unsigned char ch) {
    if (ch >= '0' && ch <= '9') return ch - '0';
    ch = (unsigned char)tolower(ch);
    return ch >= 'a' && ch <= 'f' ? ch - 'a' + 10 : -1;
}

Str fortran_lsp_path_of_uri(StrView uri) {
    if (sv_starts_with(uri, SV_LIT("file://"))) uri = sv_sub(uri, 7, uri.len - 7);
    Str path = STR_INIT;
    for (size_t i = 0; i < uri.len && uri.ptr[i] != '?' && uri.ptr[i] != '#'; ++i) {
        const char ch = uri.ptr[i];
        if (ch == '%' && i + 2 < uri.len) {
            const int hi = hex_value((unsigned char)uri.ptr[i + 1]), lo = hex_value((unsigned char)uri.ptr[i + 2]);
            if (hi >= 0 && lo >= 0) {
                str_push(&path, (char)((hi << 4) | lo));
                i += 2;
                continue;
            }
        }
        str_push(&path, ch);
    }
    return path;
}

Str fortran_lsp_uri_of_path(StrView path) {
    static const char hex[] = "0123456789ABCDEF";
    Str uri = str_from(SV_LIT("file://"));
    for (size_t i = 0; i < path.len; ++i) {
        const unsigned char ch = (unsigned char)path.ptr[i];
        if (isalnum(ch) || ch == '/' || ch == '-' || ch == '_' || ch == '.' || ch == '~') {
            str_push(&uri, (char)ch);
        } else {
            str_push(&uri, '%');
            str_push(&uri, hex[ch >> 4]);
            str_push(&uri, hex[ch & 15]);
        }
    }
    return uri;
}
