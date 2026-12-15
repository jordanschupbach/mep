#include "zig_lsp_protocol.h"

#include "rpc_json.h"

static ZigLspMethod zig_lsp_method(StrView method) {
    static const struct {
        StrView name;
        ZigLspMethod method;
    } methods[] = {
        {{"initialize", sizeof("initialize") - 1}, ZIG_LSP_INITIALIZE},
        {{"shutdown", sizeof("shutdown") - 1}, ZIG_LSP_SHUTDOWN},
        {{"exit", sizeof("exit") - 1}, ZIG_LSP_EXIT},
        {{"initialized", sizeof("initialized") - 1}, ZIG_LSP_INITIALIZED},
        {{"workspace/didChangeConfiguration", sizeof("workspace/didChangeConfiguration") - 1}, ZIG_LSP_DID_CHANGE_CONFIGURATION},
        {{"$/setTrace", sizeof("$/setTrace") - 1}, ZIG_LSP_SET_TRACE},
        {{"textDocument/didSave", sizeof("textDocument/didSave") - 1}, ZIG_LSP_DID_SAVE},
        {{"textDocument/didOpen", sizeof("textDocument/didOpen") - 1}, ZIG_LSP_DID_OPEN},
        {{"textDocument/didChange", sizeof("textDocument/didChange") - 1}, ZIG_LSP_DID_CHANGE},
        {{"textDocument/didClose", sizeof("textDocument/didClose") - 1}, ZIG_LSP_DID_CLOSE},
        {{"textDocument/completion", sizeof("textDocument/completion") - 1}, ZIG_LSP_COMPLETION},
        {{"textDocument/hover", sizeof("textDocument/hover") - 1}, ZIG_LSP_HOVER},
        {{"textDocument/documentSymbol", sizeof("textDocument/documentSymbol") - 1}, ZIG_LSP_DOCUMENT_SYMBOL},
        {{"textDocument/foldingRange", sizeof("textDocument/foldingRange") - 1}, ZIG_LSP_FOLDING_RANGE},
        {{"textDocument/definition", sizeof("textDocument/definition") - 1}, ZIG_LSP_DEFINITION},
        {{"textDocument/references", sizeof("textDocument/references") - 1}, ZIG_LSP_REFERENCES},
        {{"textDocument/documentHighlight", sizeof("textDocument/documentHighlight") - 1}, ZIG_LSP_DOCUMENT_HIGHLIGHT},
        {{"textDocument/signatureHelp", sizeof("textDocument/signatureHelp") - 1}, ZIG_LSP_SIGNATURE_HELP},
        {{"textDocument/prepareRename", sizeof("textDocument/prepareRename") - 1}, ZIG_LSP_PREPARE_RENAME},
        {{"textDocument/rename", sizeof("textDocument/rename") - 1}, ZIG_LSP_RENAME},
        {{"textDocument/formatting", sizeof("textDocument/formatting") - 1}, ZIG_LSP_FORMATTING},
        {{"textDocument/rangeFormatting", sizeof("textDocument/rangeFormatting") - 1}, ZIG_LSP_RANGE_FORMATTING},
        {{"completionItem/resolve", sizeof("completionItem/resolve") - 1}, ZIG_LSP_RESOLVE},
    };
    for (size_t i = 0; i < sizeof(methods) / sizeof(*methods); i++) {
        if (sv_eq(method, methods[i].name)) return methods[i].method;
    }
    return ZIG_LSP_UNKNOWN;
}

static ZigLspMethod zig_lsp_dispatch(ZigLspSession *session, StrView method, bool has_id) {
    ZigLspMethod action = zig_lsp_method(method);
    switch (action) {
        case ZIG_LSP_SHUTDOWN:
            session->shutting_down = true;
            return action;
        case ZIG_LSP_EXIT:
            session->exit_code = session->shutting_down ? 0 : 1;
            session->running = false;
            return ZIG_LSP_IGNORE;
        case ZIG_LSP_INITIALIZED:
        case ZIG_LSP_DID_CHANGE_CONFIGURATION:
        case ZIG_LSP_SET_TRACE:
        case ZIG_LSP_DID_SAVE: return ZIG_LSP_IGNORE;
        case ZIG_LSP_INITIALIZE:
        case ZIG_LSP_DID_OPEN:
        case ZIG_LSP_DID_CHANGE:
        case ZIG_LSP_DID_CLOSE: return action;
        default: return has_id ? action : ZIG_LSP_IGNORE;
    }
}


JsonValue zig_lsp_capabilities(void) {
    JsonValue result = {0};
    JsonValue *caps = json_object_set(&result, SV_LIT("capabilities"));
    json_set_string(json_object_set(caps, SV_LIT("positionEncoding")), SV_LIT("utf-8"));

    JsonValue *sync = json_object_set(caps, SV_LIT("textDocumentSync"));
    json_set_bool(json_object_set(sync, SV_LIT("openClose")), true);
    json_set_number(json_object_set(sync, SV_LIT("change")), 1);
    json_set_bool(json_object_set(sync, SV_LIT("save")), false);

    JsonValue *completion = json_object_set(caps, SV_LIT("completionProvider"));
    json_set_bool(json_object_set(completion, SV_LIT("resolveProvider")), false);
    JsonValue *triggers = json_object_set(completion, SV_LIT("triggerCharacters"));
    json_set_string(json_array_push(triggers), SV_LIT("."));

    JsonValue *signature = json_object_set(caps, SV_LIT("signatureHelpProvider"));
    triggers = json_object_set(signature, SV_LIT("triggerCharacters"));
    json_set_string(json_array_push(triggers), SV_LIT("("));
    json_set_string(json_array_push(triggers), SV_LIT(","));

    const char *providers[] = {"hoverProvider", "documentSymbolProvider", "foldingRangeProvider",
                               "definitionProvider", "referencesProvider", "documentHighlightProvider"};
    for (size_t i = 0; i < sizeof(providers) / sizeof(*providers); i++)
        json_set_bool(json_object_set(caps, sv_from_cstr(providers[i])), true);
    JsonValue *rename = json_object_set(caps, SV_LIT("renameProvider"));
    json_set_bool(json_object_set(rename, SV_LIT("prepareProvider")), true);
    json_set_bool(json_object_set(caps, SV_LIT("documentFormattingProvider")), true);
    json_set_bool(json_object_set(caps, SV_LIT("documentRangeFormattingProvider")), true);

    JsonValue *info = json_object_set(&result, SV_LIT("serverInfo"));
    json_set_string(json_object_set(info, SV_LIT("name")), SV_LIT("mep-zig-lsp"));
    json_set_string(json_object_set(info, SV_LIT("version")), SV_LIT("1"));
    return result;
}

static void position(JsonValue *out, int line, int column) {
    json_set_number(json_object_set(out, SV_LIT("line")), line);
    json_set_number(json_object_set(out, SV_LIT("character")), column);
}

static void set_range(JsonValue *object, ZigLspWireRange range) {
    position(json_object_set(object, SV_LIT("start")), range.line, range.column);
    position(json_object_set(object, SV_LIT("end")), range.end_line, range.end_column);
}

static void set_edit(JsonValue *edit, ZigLspWireRange range, StrView text) {
    set_range(json_object_set(edit, SV_LIT("range")), range);
    json_set_string(json_object_set(edit, SV_LIT("newText")), text);
}

void zig_lsp_add_text_edit(JsonValue *edits, ZigLspWireRange range, StrView text) {
    set_edit(json_array_push(edits), range, text);
}

JsonValue zig_lsp_completion_list(void) {
    JsonValue list = {0};
    json_set_bool(json_object_set(&list, SV_LIT("isIncomplete")), false);
    json_set_array(json_object_set(&list, SV_LIT("items")));
    return list;
}

void zig_lsp_add_completion(JsonValue *list, size_t index, StrView label, StrView text, int kind,
                            StrView detail, StrView documentation, int line, int start, int end) {
    JsonValue *item = json_array_push(json_object_set(list, SV_LIT("items")));
    json_set_string(json_object_set(item, SV_LIT("label")), label);
    json_set_number(json_object_set(item, SV_LIT("kind")), kind);
    json_set_string(json_object_set(item, SV_LIT("insertText")), text);
    json_set_number(json_object_set(item, SV_LIT("insertTextFormat")), 1);
    if (detail.len) json_set_string(json_object_set(item, SV_LIT("detail")), detail);
    if (documentation.len) {
        JsonValue *doc = json_object_set(item, SV_LIT("documentation"));
        json_set_string(json_object_set(doc, SV_LIT("kind")), SV_LIT("markdown"));
        json_set_string(json_object_set(doc, SV_LIT("value")), documentation);
    }
    Str order = str_printf("%04zu", index);
    json_set_string(json_object_set(item, SV_LIT("sortText")), str_view(&order));
    str_free(&order);

    set_edit(json_object_set(item, SV_LIT("textEdit")), (ZigLspWireRange){line, start, line, end}, text);
}

void zig_lsp_publish_diagnostics(StrView uri, JsonValue diagnostics) {
    JsonValue note = {0};
    json_set_string(json_object_set(&note, SV_LIT("uri")), uri);
    *json_object_set(&note, SV_LIT("diagnostics")) = diagnostics;
    rpc_json_notify(SV_LIT("textDocument/publishDiagnostics"), note);
}


void zig_lsp_documents_init(ZigLspDocuments *documents, void (*destroy)(void *document)) {
    strmap_init(&documents->entries, sizeof(void *));
    documents->destroy = destroy;
}

void zig_lsp_documents_free(ZigLspDocuments *documents) {
    for (size_t i = 0; i < strmap_len(&documents->entries); i++) {
        void **slot = strmap_value_at(&documents->entries, i);
        documents->destroy(*slot);
    }
    strmap_free(&documents->entries);
}

void *zig_lsp_documents_get(const ZigLspDocuments *documents, StrView uri) {
    void *const *slot = strmap_get(&documents->entries, uri);
    return slot ? *slot : NULL;
}

void zig_lsp_documents_set(ZigLspDocuments *documents, StrView uri, void *document) {
    bool added;
    void **slot = strmap_put(&documents->entries, uri, &added);
    if (!added) documents->destroy(*slot);
    *slot = document;
}

void zig_lsp_documents_remove(ZigLspDocuments *documents, StrView uri) {
    void *document;
    if (strmap_remove(&documents->entries, uri, &document)) documents->destroy(document);
}

typedef struct ZigLspDispatch {
    ZigLspSession *session;
    const ZigLspHandlers *handlers;
    void *context;
} ZigLspDispatch;

static const JsonValue *get(const JsonValue *object, StrView key) {
    return object ? json_object_get(object, key) : NULL;
}

static StrView json_text(const JsonValue *value) {
    return value && value->type == JSON_STRING ? str_view(&value->string) : SV_LIT("");
}

static void document_event(const ZigLspDispatch *dispatch, ZigLspMethod method, const JsonValue *params) {
    const JsonValue *document = get(params, SV_LIT("textDocument"));
    StrView uri = json_text(get(document, SV_LIT("uri")));
    const ZigLspHandlers *handlers = dispatch->handlers;
    void *context = dispatch->context;
    if (method == ZIG_LSP_DID_CLOSE) {
        handlers->close_document(context, uri);
        JsonValue diagnostics = {0};
        json_set_array(&diagnostics);
        zig_lsp_publish_diagnostics(uri, diagnostics);
        return;
    }
    if (method == ZIG_LSP_DID_OPEN) {
        handlers->set_document(context, uri, json_text(get(document, SV_LIT("text"))));
    } else {
        const JsonValue *changes = get(params, SV_LIT("contentChanges"));
        if (changes && changes->type == JSON_ARRAY && changes->len) {
            const JsonValue *change = &changes->items[changes->len - 1];
            handlers->set_document(context, uri, json_text(get(change, SV_LIT("text"))));
        }
    }
    handlers->publish_document(context, uri);
}

static void receive_message(void *context, StrView name, const JsonValue *id, const JsonValue *params) {
    const ZigLspDispatch *dispatch = context;
    ZigLspMethod method = zig_lsp_dispatch(dispatch->session, name, id != NULL);
    switch (method) {
        case ZIG_LSP_IGNORE: return;
        case ZIG_LSP_INITIALIZE: rpc_json_reply(id, zig_lsp_capabilities()); return;
        case ZIG_LSP_SHUTDOWN: rpc_json_reply(id, (JsonValue){0}); return;
        case ZIG_LSP_DID_OPEN:
        case ZIG_LSP_DID_CHANGE:
        case ZIG_LSP_DID_CLOSE: document_event(dispatch, method, params); return;
        // These features have no analysis implementation in the Zig server yet.
        case ZIG_LSP_HOVER:
        case ZIG_LSP_DEFINITION:
        case ZIG_LSP_SIGNATURE_HELP:
        case ZIG_LSP_PREPARE_RENAME: rpc_json_reply(id, (JsonValue){0}); return;
        case ZIG_LSP_DOCUMENT_SYMBOL:
        case ZIG_LSP_FOLDING_RANGE:
        case ZIG_LSP_REFERENCES:
        case ZIG_LSP_DOCUMENT_HIGHLIGHT: {
            JsonValue result = {0};
            json_set_array(&result);
            rpc_json_reply(id, result);
            return;
        }
        case ZIG_LSP_RENAME:
            rpc_json_reply_error(id, -32803, SV_LIT("rename is not supported yet"));
            return;
        case ZIG_LSP_RESOLVE: {
            JsonValue result = {0};
            if (params) json_copy(&result, params);
            rpc_json_reply(id, result);
            return;
        }
        case ZIG_LSP_UNKNOWN: {
            Str error = {0};
            str_append_cstr(&error, "Unsupported method: ");
            str_append(&error, name);
            rpc_json_reply_error(id, -32601, str_view(&error));
            str_free(&error);
            return;
        }
        default: dispatch->handlers->request(dispatch->context, method, id, params); return;
    }
}

void zig_lsp_receive(ZigLspSession *session, const ZigLspHandlers *handlers, void *context, StrView body) {
    ZigLspDispatch dispatch = {session, handlers, context};
    rpc_json_receive(body, &dispatch, receive_message);
}
