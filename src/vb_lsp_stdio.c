#include "vb_lsp_stdio.h"

#include <limits.h>
#include <stdlib.h>

#include "lsp_uri.h"
#include "rpc_json.h"
#include "rpc_stdio.h"
#include "vb_lsp_responses.h"

typedef ARRAY(StrView) DocumentLines;

typedef struct OpenDocument {
    Str text;
    DocumentLines lines;
    VbNativeDocument *analysis;
} OpenDocument;

typedef struct VbServer {
    StrMap documents;
    bool running, shutting_down;
    int exit_code;
} VbServer;

static const JsonValue *member(const JsonValue *value, StrView key) {
    return value ? json_object_get(value, key) : NULL;
}

static StrView string_value(const JsonValue *value) {
    return value && value->type == JSON_STRING ? str_view(&value->string) : SV_LIT("");
}

static int integer(const JsonValue *value) {
    if (!value || value->type != JSON_NUMBER) return 0;
    return value->number > (double)INT_MIN - 1 && value->number < (double)INT_MAX + 1 ? (int)value->number : INT_MIN;
}

static Str uri_path(StrView uri) {
    return sv_starts_with(uri, SV_LIT("file://")) ? lsp_uri_to_path(uri) : (Str)STR_INIT;
}

static void free_document(OpenDocument *doc) {
    vb_lsp_document_free(doc->analysis);
    array_free(&doc->lines);
    str_free(&doc->text);
}

static OpenDocument *set_document(VbServer *server, StrView uri, StrView text) {
    OpenDocument next = {0};
    next.text = str_from(text);
    StrView rest = str_view(&next.text), line;
    while (sv_split_next(&rest, '\n', &line)) {
        if (line.len && line.ptr[line.len - 1] == '\r') line.len--;
        array_push(&next.lines, line);
    }
    Str path = uri_path(uri);
    next.analysis = vb_lsp_analyze(next.lines.items, next.lines.len, str_view(&path));
    str_free(&path);
    OpenDocument *slot = strmap_put(&server->documents, uri, NULL);
    free_document(slot);
    *slot = next;
    return slot;
}

static OpenDocument *document(VbServer *server, StrView uri) {
    OpenDocument *doc = strmap_get(&server->documents, uri);
    return doc ? doc : set_document(server, uri, SV_LIT(""));
}

static void publish(StrView uri, const VbNativeDocument *doc) {
    rpc_json_notify(SV_LIT("textDocument/publishDiagnostics"), vb_lsp_diagnostics_json(doc, uri));
}

static void initialize(const JsonValue *params) {
    StrList roots = STRLIST_INIT;
    const JsonValue *folders = member(params, SV_LIT("workspaceFolders"));
    if (folders && folders->type == JSON_ARRAY) {
        for (size_t i = 0; i < folders->len; i++) {
            Str path = uri_path(string_value(member(&folders->items[i], SV_LIT("uri"))));
            if (path.len) strlist_push(&roots, str_view(&path));
            str_free(&path);
        }
    }
    if (!roots.len) {
        Str root = uri_path(string_value(member(params, SV_LIT("rootUri"))));
        if (!root.len) str_set(&root, string_value(member(params, SV_LIT("rootPath"))));
        if (root.len) strlist_push(&roots, str_view(&root));
        str_free(&root);
    }
    DocumentLines views = ARRAY_INIT;
    for (size_t i = 0; i < roots.len; i++) array_push(&views, str_view(&roots.items[i]));
    vb_lsp_set_workspace(views.items, views.len);
    array_free(&views);
    strlist_free(&roots);
}

typedef enum Request {
    UNKNOWN, COMPLETION, HOVER, SYMBOLS, FOLDS, DEFINITION, REFERENCES, HIGHLIGHTS,
    SIGNATURE, PREPARE_RENAME, RENAME, FORMAT, RANGE_FORMAT
} Request;

static Request request_kind(StrView method) {
    static const struct { const char *method; Request request; } requests[] = {
        {"textDocument/completion", COMPLETION}, {"textDocument/hover", HOVER},
        {"textDocument/documentSymbol", SYMBOLS}, {"textDocument/foldingRange", FOLDS},
        {"textDocument/definition", DEFINITION}, {"textDocument/references", REFERENCES},
        {"textDocument/documentHighlight", HIGHLIGHTS}, {"textDocument/signatureHelp", SIGNATURE},
        {"textDocument/prepareRename", PREPARE_RENAME}, {"textDocument/rename", RENAME},
        {"textDocument/formatting", FORMAT}, {"textDocument/rangeFormatting", RANGE_FORMAT}
    };
    for (size_t i = 0; i < sizeof(requests) / sizeof(requests[0]); i++) {
        if (sv_eq_cstr(method, requests[i].method)) return requests[i].request;
    }
    return UNKNOWN;
}

static JsonValue format_result(const OpenDocument *doc, const JsonValue *params, bool ranged, Str *error) {
    const JsonValue *options = member(params, SV_LIT("options"));
    int indent = integer(member(options, SV_LIT("tabSize")));
    int first = -1, last = -1;
    if (ranged) {
        const JsonValue *range = member(params, SV_LIT("range"));
        const JsonValue *start = member(range, SV_LIT("start"));
        const JsonValue *end = member(range, SV_LIT("end"));
        first = integer(member(start, SV_LIT("line")));
        last = integer(member(end, SV_LIT("line")));
        if (!integer(member(end, SV_LIT("character"))) && last > first) last--;
    }
    return vb_lsp_format_json(doc->lines.items, doc->lines.len, indent, first, last, error);
}

static JsonValue query_result(const OpenDocument *doc, StrView uri, Request request,
                              const JsonValue *params, Str *error) {
    const JsonValue *position = member(params, SV_LIT("position"));
    int line = integer(member(position, SV_LIT("line")));
    int col = integer(member(position, SV_LIT("character")));
    if (request == SYMBOLS) return vb_lsp_symbols_json(doc->analysis);
    if (request == FOLDS) return vb_lsp_folds_json(doc->analysis);
    if (request == PREPARE_RENAME) return vb_lsp_prepare_rename_json(doc->analysis, line, col);
    if (request == FORMAT || request == RANGE_FORMAT) return format_result(doc, params, request == RANGE_FORMAT, error);

    VbNativeFiles files = vb_lsp_files(doc->analysis);
    const VbResolveContext ctx = {doc->analysis->source, files.items, files.len};
    JsonValue out = {0};
    switch (request) {
    case COMPLETION: out = vb_lsp_completion_json(&ctx, line, col); break;
    case HOVER: out = vb_lsp_hover_json(&ctx, line, col); break;
    case DEFINITION: out = vb_lsp_definition_json(&ctx, uri, line, col); break;
    case REFERENCES:
    case HIGHLIGHTS: {
        const JsonValue *context = member(params, SV_LIT("context"));
        const JsonValue *include = member(context, SV_LIT("includeDeclaration"));
        bool include_declaration = !context || (include && include->type == JSON_BOOL && include->boolean);
        out = vb_lsp_references_json(&ctx, uri, line, col, request == HIGHLIGHTS, include_declaration);
        break;
    }
    case RENAME:
        out = vb_lsp_rename_json(&ctx, uri, line, col, string_value(member(params, SV_LIT("newName"))), error);
        break;
    case SIGNATURE: out = vb_lsp_signature_json(&ctx, line, col); break;
    default: break;
    }
    array_free(&files);
    return out;
}

static void handle(void *context, StrView method, const JsonValue *id, const JsonValue *params) {
    VbServer *server = context;
    const JsonValue *text_doc = member(params, SV_LIT("textDocument"));
    StrView uri = string_value(member(text_doc, SV_LIT("uri")));
    if (sv_eq_cstr(method, "initialize")) {
        initialize(params);
        rpc_json_reply(id, vb_lsp_capabilities());
    } else if (sv_eq_cstr(method, "shutdown")) {
        server->shutting_down = true;
        rpc_json_reply(id, (JsonValue){0});
    } else if (sv_eq_cstr(method, "exit")) {
        server->exit_code = server->shutting_down ? 0 : 1;
        server->running = false;
    } else if (sv_eq_cstr(method, "textDocument/didSave")) {
        Str path = uri_path(uri);
        if (path.len) vb_lsp_index_file(str_view(&path));
        str_free(&path);
    } else if (sv_eq_cstr(method, "textDocument/didOpen")) {
        OpenDocument *doc = set_document(server, uri, string_value(member(text_doc, SV_LIT("text"))));
        publish(uri, doc->analysis);
    } else if (sv_eq_cstr(method, "textDocument/didChange")) {
        const JsonValue *changes = member(params, SV_LIT("contentChanges"));
        if (changes && changes->type == JSON_ARRAY && changes->len) {
            const JsonValue *last = &changes->items[changes->len - 1];
            set_document(server, uri, string_value(member(last, SV_LIT("text"))));
        }
        publish(uri, document(server, uri)->analysis);
    } else if (sv_eq_cstr(method, "textDocument/didClose")) {
        OpenDocument closed;
        if (strmap_remove(&server->documents, uri, &closed)) free_document(&closed);
        publish(uri, NULL);
    } else if (id && !sv_eq_cstr(method, "initialized") && !sv_eq_cstr(method, "workspace/didChangeConfiguration") &&
               !sv_eq_cstr(method, "$/setTrace")) {
        if (sv_eq_cstr(method, "completionItem/resolve")) {
            JsonValue result = {0};
            if (params) json_copy(&result, params);
            rpc_json_reply(id, result);
            return;
        }
        Request request = request_kind(method);
        if (request == UNKNOWN) {
            Str error = str_from_cstr("Unsupported method: ");
            str_append(&error, method);
            rpc_json_reply_error(id, -32601, str_view(&error));
            str_free(&error);
            return;
        }
        Str error = STR_INIT;
        JsonValue result = query_result(document(server, uri), uri, request, params, &error);
        if (error.len) {
            rpc_json_reply_error(id, -32803, str_view(&error));
            json_free(&result);
        } else {
            rpc_json_reply(id, result);
        }
        str_free(&error);
    }
}

static void receive(void *context, StrView body) {
    rpc_json_receive(body, context, handle);
}

static bool running(void *context) {
    VbServer *server = context;
    return server->running;
}

int vb_lsp_stdio_main(void) {
    VbServer server = {0};
    server.running = true;
    server.exit_code = 1;
    strmap_init(&server.documents, sizeof(OpenDocument));
    rpc_stdio_run(&server, running, receive);
    for (size_t i = 0; i < strmap_len(&server.documents); i++)
        free_document(strmap_value_at(&server.documents, i));
    strmap_free(&server.documents);
    return server.exit_code;
}
