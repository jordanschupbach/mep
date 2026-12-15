// GAP's full-sync UTF-8 LSP session.
#include "gap_lsp_server_bridge.h"

#include "gap_lsp_workspace.h"
#include "rpc_json.h"
#include "rpc_stdio.h"

#include <limits.h>

typedef struct OpenDocument {
    GapPackageContext *context;
    GapLspDocument *analysis;
} OpenDocument;

typedef struct GapServer {
    GapWorkspace *workspace;
    StrMap documents;
    bool running, shutting_down;
    int exit_code;
} GapServer;

static void string_field(JsonValue *object, StrView key, StrView value) {
    json_set_string(json_object_set(object, key), value);
}

static void int_field(JsonValue *object, StrView key, int value) {
    json_set_number(json_object_set(object, key), value);
}

static void bool_field(JsonValue *object, StrView key, bool value) {
    json_set_bool(json_object_set(object, key), value);
}

static const JsonValue *get(const JsonValue *object, StrView key) {
    return object ? json_object_get(object, key) : NULL;
}

static StrView string_value(const JsonValue *value) {
    return value && value->type == JSON_STRING ? str_view(&value->string) : (StrView){0};
}

static int int_value(const JsonValue *value) {
    if (!value || value->type != JSON_NUMBER || !(value->number >= INT_MIN && value->number <= INT_MAX)) return 0;
    return (int)value->number;
}

static JsonValue position(int line, int column) {
    JsonValue value = {0};
    int_field(&value, SV_LIT("line"), line);
    int_field(&value, SV_LIT("character"), column);
    return value;
}

static JsonValue range_value(GapNativeRange range) {
    JsonValue value = {0};
    *json_object_set(&value, SV_LIT("start")) = position(range.line, range.col);
    *json_object_set(&value, SV_LIT("end")) = position(range.end_line, range.end_col);
    return value;
}

static JsonValue markdown(StrView text) {
    JsonValue value = {0};
    string_field(&value, SV_LIT("kind"), SV_LIT("markdown"));
    string_field(&value, SV_LIT("value"), text);
    return value;
}

static JsonValue edit_value(GapNativeRange range, StrView text) {
    JsonValue value = {0};
    *json_object_set(&value, SV_LIT("range")) = range_value(range);
    string_field(&value, SV_LIT("newText"), text);
    return value;
}

static JsonValue capabilities(void) {
    JsonValue sync = {0}, completion = {0}, signature = {0}, rename = {0};
    bool_field(&sync, SV_LIT("openClose"), true);
    int_field(&sync, SV_LIT("change"), 1);
    bool_field(&sync, SV_LIT("save"), false);
    bool_field(&completion, SV_LIT("resolveProvider"), false);
    json_set_string(json_array_push(json_object_set(&completion, SV_LIT("triggerCharacters"))), SV_LIT("."));
    JsonValue *triggers = json_object_set(&signature, SV_LIT("triggerCharacters"));
    json_set_string(json_array_push(triggers), SV_LIT("("));
    json_set_string(json_array_push(triggers), SV_LIT(","));
    bool_field(&rename, SV_LIT("prepareProvider"), true);

    JsonValue caps = {0}, info = {0}, result = {0};
    string_field(&caps, SV_LIT("positionEncoding"), SV_LIT("utf-8"));
    *json_object_set(&caps, SV_LIT("textDocumentSync")) = sync;
    *json_object_set(&caps, SV_LIT("completionProvider")) = completion;
    *json_object_set(&caps, SV_LIT("signatureHelpProvider")) = signature;
    bool_field(&caps, SV_LIT("hoverProvider"), true);
    bool_field(&caps, SV_LIT("documentSymbolProvider"), true);
    bool_field(&caps, SV_LIT("foldingRangeProvider"), true);
    bool_field(&caps, SV_LIT("definitionProvider"), true);
    bool_field(&caps, SV_LIT("referencesProvider"), true);
    bool_field(&caps, SV_LIT("documentHighlightProvider"), true);
    *json_object_set(&caps, SV_LIT("renameProvider")) = rename;
    bool_field(&caps, SV_LIT("documentFormattingProvider"), true);
    bool_field(&caps, SV_LIT("documentRangeFormattingProvider"), true);
    string_field(&info, SV_LIT("name"), SV_LIT("mep-gap-lsp"));
    string_field(&info, SV_LIT("version"), SV_LIT("1"));
    *json_object_set(&result, SV_LIT("capabilities")) = caps;
    *json_object_set(&result, SV_LIT("serverInfo")) = info;
    return result;
}

static OpenDocument *set_document(GapServer *server, StrView uri, StrView text) {
    bool added;
    OpenDocument *doc = strmap_put(&server->documents, uri, &added);
    if (added) {
        Str path = gap_workspace_path_of_uri(uri);
        doc->context = gap_workspace_context(server->workspace, str_view(&path));
        str_free(&path);
    }
    Str normalized = gap_document_normalize_lines(text);
    GapDocumentOptions options = gap_package_options(doc->context);
    GapLspDocument *analysis = gap_document_analyze(str_view(&normalized), &options);
    str_free(&normalized);
    gap_document_free(doc->analysis);
    doc->analysis = analysis;
    return doc;
}

static const GapLspDocument *analysis(GapServer *server, StrView uri) {
    const OpenDocument *doc = strmap_get(&server->documents, uri);
    return doc ? doc->analysis : set_document(server, uri, SV_LIT(""))->analysis;
}

static void release_document(OpenDocument *doc) {
    gap_document_free(doc->analysis);
    gap_package_context_free(doc->context);
}

static void append_diagnostic(void *data, GapNativeDiagnostic diagnostic) {
    JsonValue *value = json_array_push(data);
    *json_object_set(value, SV_LIT("range")) = range_value(diagnostic.range);
    int_field(value, SV_LIT("severity"), diagnostic.severity);
    string_field(value, SV_LIT("code"), diagnostic.code);
    string_field(value, SV_LIT("source"), SV_LIT("gap"));
    string_field(value, SV_LIT("message"), diagnostic.message);
    if (diagnostic.unnecessary) {
        JsonValue *tags = json_object_set(value, SV_LIT("tags"));
        json_set_number(json_array_push(tags), 1);
    }
}

static void publish(StrView uri, const GapLspDocument *doc) {
    JsonValue items = {0}, note = {0};
    json_set_array(&items);
    if (doc) gap_document_diagnostics(doc, append_diagnostic, &items);
    string_field(&note, SV_LIT("uri"), uri);
    *json_object_set(&note, SV_LIT("diagnostics")) = items;
    rpc_json_notify(SV_LIT("textDocument/publishDiagnostics"), note);
}

typedef struct CompletionOutput {
    JsonValue *items;
    size_t index;
    int line;
} CompletionOutput;

static void append_completion(void *data, GapNativeCompletion item) {
    CompletionOutput *out = data;
    JsonValue *value = json_array_push(out->items);
    string_field(value, SV_LIT("label"), item.label);
    int_field(value, SV_LIT("kind"), item.kind);
    string_field(value, SV_LIT("insertText"), item.label);
    int_field(value, SV_LIT("insertTextFormat"), 1);
    if (item.detail.len) string_field(value, SV_LIT("detail"), item.detail);
    if (item.documentation.len) *json_object_set(value, SV_LIT("documentation")) = markdown(item.documentation);
    Str order = str_printf("%04zu", out->index++);
    string_field(value, SV_LIT("sortText"), str_view(&order));
    str_free(&order);
    GapNativeRange range = {out->line, item.start, out->line, item.end};
    *json_object_set(value, SV_LIT("textEdit")) = edit_value(range, item.label);
}

static JsonValue completion(const GapLspDocument *doc, int line, int col) {
    JsonValue items = {0}, value = {0};
    json_set_array(&items);
    CompletionOutput out = {.items = &items, .line = line};
    gap_document_complete(doc, line, col, append_completion, &out);
    bool_field(&value, SV_LIT("isIncomplete"), false);
    *json_object_set(&value, SV_LIT("items")) = items;
    return value;
}

static JsonValue hover_at(const GapLspDocument *doc, int line, int col) {
    GapNativeHover hover = gap_document_hover(doc, line, col);
    JsonValue value = {0};
    if (hover.text.len) {
        *json_object_set(&value, SV_LIT("contents")) = markdown(str_view(&hover.text));
        *json_object_set(&value, SV_LIT("range")) = range_value(hover.range);
    }
    str_free(&hover.text);
    return value;
}

static void append_symbol(void *data, GapNativeSymbol symbol) {
    JsonValue *value = json_array_push(data);
    string_field(value, SV_LIT("name"), symbol.name);
    if (symbol.detail.len) string_field(value, SV_LIT("detail"), symbol.detail);
    int_field(value, SV_LIT("kind"), symbol.kind);
    *json_object_set(value, SV_LIT("range")) = range_value(symbol.range);
    *json_object_set(value, SV_LIT("selectionRange")) = range_value(symbol.selection);
}

static JsonValue symbols(const GapLspDocument *doc) {
    JsonValue result = {0};
    json_set_array(&result);
    gap_document_symbols(doc, append_symbol, &result);
    return result;
}

static void append_fold(void *data, GapNativeFold fold) {
    JsonValue *value = json_array_push(data);
    int_field(value, SV_LIT("startLine"), fold.start);
    int_field(value, SV_LIT("endLine"), fold.end);
    if (fold.comment) string_field(value, SV_LIT("kind"), SV_LIT("comment"));
}

static JsonValue folds(const GapLspDocument *doc) {
    JsonValue result = {0};
    json_set_array(&result);
    gap_document_folds(doc, append_fold, &result);
    return result;
}

typedef struct ReferenceOutput {
    JsonValue *items;
    StrView uri;
    bool include_declaration, highlight;
} ReferenceOutput;

static void append_location(void *data, GapNativeRange range) {
    ReferenceOutput *out = data;
    JsonValue *value = json_array_push(out->items);
    string_field(value, SV_LIT("uri"), out->uri);
    *json_object_set(value, SV_LIT("range")) = range_value(range);
}

static void append_reference(void *data, GapNativeRange range, bool declaration) {
    ReferenceOutput *out = data;
    if (out->highlight) {
        JsonValue *value = json_array_push(out->items);
        *json_object_set(value, SV_LIT("range")) = range_value(range);
        int_field(value, SV_LIT("kind"), declaration ? 3 : 2);
    } else if (!declaration || out->include_declaration) {
        append_location(out, range);
    }
}

static JsonValue definition(const GapLspDocument *doc, StrView uri, int line, int col) {
    JsonValue items = {0};
    ReferenceOutput out = {.items = &items, .uri = uri};
    gap_document_definition(doc, line, col, append_location, &out);
    return items;
}

static JsonValue references(const GapLspDocument *doc, StrView uri, int line, int col,
                            const JsonValue *context, bool highlight) {
    JsonValue items = {0};
    json_set_array(&items);
    const JsonValue *include = get(context, SV_LIT("includeDeclaration"));
    ReferenceOutput out = {
        .items = &items, .uri = uri, .highlight = highlight,
        .include_declaration = !context || (include && include->type == JSON_BOOL && include->boolean),
    };
    gap_document_references(doc, line, col, append_reference, &out);
    return items;
}

static JsonValue prepare_rename(const GapLspDocument *doc, int line, int col) {
    GapNativeRenameTarget target = gap_document_prepare_rename(doc, line, col);
    JsonValue out = {0};
    if (target.found) {
        *json_object_set(&out, SV_LIT("range")) = range_value(target.range);
        string_field(&out, SV_LIT("placeholder"), target.placeholder);
    }
    return out;
}

typedef struct EditOutput {
    JsonValue *items;
    StrView name;
} EditOutput;

static void append_rename(void *data, GapNativeRange range) {
    EditOutput *out = data;
    *json_array_push(out->items) = edit_value(range, out->name);
}

static JsonValue rename_at(const GapLspDocument *doc, StrView uri, int line, int col, StrView name, Str *error) {
    JsonValue items = {0}, result = {0};
    json_set_array(&items);
    EditOutput out = {&items, name};
    if (gap_document_rename(doc, line, col, name, append_rename, &out, error)) {
        *json_object_set(json_object_set(&result, SV_LIT("changes")), uri) = items;
    } else {
        json_free(&items);
    }
    return result;
}

static JsonValue signature_at(const GapLspDocument *doc, int line, int col) {
    GapNativeSignature signature = gap_document_signature(doc, line, col);
    JsonValue out = {0};
    if (signature.label.len) {
        JsonValue parameters = {0}, item = {0}, signatures = {0};
        json_set_array(&parameters);
        for (size_t i = 0; i < signature.params.len; i++) {
            string_field(json_array_push(&parameters), SV_LIT("label"), str_view(&signature.params.items[i]));
        }
        string_field(&item, SV_LIT("label"), str_view(&signature.label));
        if (signature.documentation.len)
            *json_object_set(&item, SV_LIT("documentation")) = markdown(str_view(&signature.documentation));
        *json_object_set(&item, SV_LIT("parameters")) = parameters;
        *json_array_push(&signatures) = item;
        *json_object_set(&out, SV_LIT("signatures")) = signatures;
        int_field(&out, SV_LIT("activeSignature"), 0);
        int_field(&out, SV_LIT("activeParameter"), signature.active_param);
    }
    gap_lsp_signature_free(&signature);
    return out;
}

static JsonValue format(const GapLspDocument *doc, Str *error) {
    GapLspFormatEdit edit;
    JsonValue items = {0};
    json_set_array(&items);
    if (gap_document_format(doc, &edit, error)) {
        GapNativeRange range = {edit.line, edit.col, edit.end_line, edit.end_col};
        *json_array_push(&items) = edit_value(range, str_view(&edit.text));
        str_free(&edit.text);
    }
    return items;
}

static void dispatch_request(GapServer *server, StrView method, const JsonValue *id, const JsonValue *params, StrView uri) {
    const JsonValue *position_value = get(params, SV_LIT("position"));
    int line = int_value(get(position_value, SV_LIT("line")));
    int col = int_value(get(position_value, SV_LIT("character")));
    JsonValue result = {0};
    Str error = {0};
    if (sv_eq(method, SV_LIT("textDocument/completion"))) {
        result = completion(analysis(server, uri), line, col);
    } else if (sv_eq(method, SV_LIT("textDocument/hover"))) {
        result = hover_at(analysis(server, uri), line, col);
    } else if (sv_eq(method, SV_LIT("textDocument/documentSymbol"))) {
        result = symbols(analysis(server, uri));
    } else if (sv_eq(method, SV_LIT("textDocument/foldingRange"))) {
        result = folds(analysis(server, uri));
    } else if (sv_eq(method, SV_LIT("textDocument/definition"))) {
        result = definition(analysis(server, uri), uri, line, col);
    } else if (sv_eq(method, SV_LIT("textDocument/references")) || sv_eq(method, SV_LIT("textDocument/documentHighlight"))) {
        result = references(analysis(server, uri), uri, line, col, get(params, SV_LIT("context")),
                            sv_eq(method, SV_LIT("textDocument/documentHighlight")));
    } else if (sv_eq(method, SV_LIT("textDocument/signatureHelp"))) {
        result = signature_at(analysis(server, uri), line, col);
    } else if (sv_eq(method, SV_LIT("textDocument/prepareRename"))) {
        result = prepare_rename(analysis(server, uri), line, col);
    } else if (sv_eq(method, SV_LIT("textDocument/rename"))) {
        result = rename_at(analysis(server, uri), uri, line, col, string_value(get(params, SV_LIT("newName"))), &error);
    } else if (sv_eq(method, SV_LIT("textDocument/formatting")) || sv_eq(method, SV_LIT("textDocument/rangeFormatting"))) {
        result = format(analysis(server, uri), &error);
    } else if (sv_eq(method, SV_LIT("completionItem/resolve"))) {
        if (params) json_copy(&result, params);
    } else {
        str_set(&error, SV_LIT("Unsupported method: "));
        str_append(&error, method);
        rpc_json_reply_error(id, -32601, str_view(&error));
        str_free(&error);
        return;
    }
    if (error.len) {
        json_free(&result);
        rpc_json_reply_error(id, -32803, str_view(&error));
    } else {
        rpc_json_reply(id, result);
    }
    str_free(&error);
}

static void handle(void *context, StrView method, const JsonValue *id, const JsonValue *params) {
    GapServer *server = context;
    const JsonValue *document = get(params, SV_LIT("textDocument"));
    StrView uri = string_value(get(document, SV_LIT("uri")));
    if (sv_eq(method, SV_LIT("initialize"))) {
        rpc_json_reply(id, capabilities());
    } else if (sv_eq(method, SV_LIT("shutdown"))) {
        server->shutting_down = true;
        rpc_json_reply(id, (JsonValue){0});
    } else if (sv_eq(method, SV_LIT("exit"))) {
        server->exit_code = server->shutting_down ? 0 : 1;
        server->running = false;
    } else if (sv_eq(method, SV_LIT("initialized")) || sv_eq(method, SV_LIT("workspace/didChangeConfiguration")) ||
               sv_eq(method, SV_LIT("$/setTrace")) || sv_eq(method, SV_LIT("textDocument/didSave"))) {
        return;
    } else if (sv_eq(method, SV_LIT("textDocument/didOpen"))) {
        OpenDocument *doc = set_document(server, uri, string_value(get(document, SV_LIT("text"))));
        publish(uri, doc->analysis);
    } else if (sv_eq(method, SV_LIT("textDocument/didChange"))) {
        const JsonValue *changes = get(params, SV_LIT("contentChanges"));
        if (changes && changes->type == JSON_ARRAY && changes->len) {
            const JsonValue *last = &changes->items[changes->len - 1];
            set_document(server, uri, string_value(get(last, SV_LIT("text"))));
        }
        publish(uri, analysis(server, uri));
    } else if (sv_eq(method, SV_LIT("textDocument/didClose"))) {
        OpenDocument old;
        if (strmap_remove(&server->documents, uri, &old)) release_document(&old);
        publish(uri, NULL);
    } else if (id) {
        dispatch_request(server, method, id, params, uri);
    }
}

static bool running(void *data) { return ((GapServer *)data)->running; }
static void receive(void *data, StrView body) { rpc_json_receive(body, data, handle); }

int gap_lsp_run_stdio(void) {
    GapServer server = {.workspace = gap_workspace_new(), .running = true, .exit_code = 1};
    strmap_init(&server.documents, sizeof(OpenDocument));
    rpc_stdio_run(&server, running, receive);
    for (size_t i = 0; i < strmap_len(&server.documents); i++) release_document(strmap_value_at(&server.documents, i));
    strmap_free(&server.documents);
    gap_workspace_free(server.workspace);
    return server.exit_code;
}
