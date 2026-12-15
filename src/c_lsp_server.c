#include "lsp_documents.h"
#include "c_lsp_server_responses.h"
#include "rpc_json.h"
#include "rpc_stdio.h"

#include <limits.h>

typedef struct CLspWireRequest {
    StrView uri, new_name;
    int line, col;
    bool include_declaration;
} CLspWireRequest;

typedef struct CLspSession {
    LspDocuments docs;
    int max_line_length;
    int exit_code;
    bool running;
    bool shutting_down;
} CLspSession;

static const struct {
    const char *name;
    CLspReferenceMethod method;
} reference_queries[] = {
    {"textDocument/references", C_LSP_REFERENCES},
    {"textDocument/documentHighlight", C_LSP_HIGHLIGHTS},
    {"textDocument/prepareRename", C_LSP_PREPARE_RENAME},
    {"textDocument/rename", C_LSP_RENAME},
};

static const JsonValue *member(const JsonValue *value, StrView key) {
    return value ? json_object_get(value, key) : NULL;
}

static JsonValue capabilities(void) {
    JsonValue result = {0};
    JsonValue *caps = json_object_set(&result, SV_LIT("capabilities"));
    json_set_string(json_object_set(caps, SV_LIT("positionEncoding")), SV_LIT("utf-8"));
    JsonValue *sync = json_object_set(caps, SV_LIT("textDocumentSync"));
    json_set_bool(json_object_set(sync, SV_LIT("openClose")), true);
    json_set_number(json_object_set(sync, SV_LIT("change")), 1);

    JsonValue *completion = json_object_set(caps, SV_LIT("completionProvider"));
    json_set_bool(json_object_set(completion, SV_LIT("resolveProvider")), false);
    JsonValue *triggers = json_object_set(completion, SV_LIT("triggerCharacters"));
    const char *const completion_triggers[] = {".", ">", "<", "\"", "/"};
    for (size_t i = 0; i < sizeof completion_triggers / sizeof completion_triggers[0]; i++) {
        json_set_string(json_array_push(triggers), sv_from_cstr(completion_triggers[i]));
    }
    JsonValue *signature = json_object_set(caps, SV_LIT("signatureHelpProvider"));
    triggers = json_object_set(signature, SV_LIT("triggerCharacters"));
    json_set_string(json_array_push(triggers), SV_LIT("("));
    json_set_string(json_array_push(triggers), SV_LIT(","));

    const char *const providers[] = {"hoverProvider", "documentSymbolProvider", "foldingRangeProvider",
                                    "definitionProvider", "referencesProvider", "documentHighlightProvider"};
    for (size_t i = 0; i < sizeof providers / sizeof providers[0]; i++) {
        json_set_bool(json_object_set(caps, sv_from_cstr(providers[i])), true);
    }
    JsonValue *rename = json_object_set(caps, SV_LIT("renameProvider"));
    json_set_bool(json_object_set(rename, SV_LIT("prepareProvider")), true);
    json_set_bool(json_object_set(caps, SV_LIT("documentFormattingProvider")), true);

    JsonValue *info = json_object_set(&result, SV_LIT("serverInfo"));
    json_set_string(json_object_set(info, SV_LIT("name")), SV_LIT("mep-c-lsp"));
    json_set_string(json_object_set(info, SV_LIT("version")), SV_LIT("1"));
    return result;
}

static StrView string_value(const JsonValue *value) {
    return value && value->type == JSON_STRING ? str_view(&value->string) : (StrView){0};
}

static int int_value(const JsonValue *value) {
    const double number = value && value->type == JSON_NUMBER ? value->number : 0;
    return number > (double)INT_MIN - 1 && number < (double)INT_MAX + 1 ? (int)number : INT_MIN;
}

static CLspWireRequest read_request(const JsonValue *params) {
    const JsonValue *document = member(params, SV_LIT("textDocument"));
    const JsonValue *position = member(params, SV_LIT("position"));
    const JsonValue *context = member(params, SV_LIT("context"));
    const JsonValue *include = member(context, SV_LIT("includeDeclaration"));
    return (CLspWireRequest){
        .uri = string_value(member(document, SV_LIT("uri"))),
        .new_name = string_value(member(params, SV_LIT("newName"))),
        .line = int_value(member(position, SV_LIT("line"))),
        .col = int_value(member(position, SV_LIT("character"))),
        .include_declaration = !context || context->type != JSON_OBJECT ||
                               (include && include->type == JSON_BOOL && include->boolean),
    };
}

static bool configure(CLspSession *session, const JsonValue *settings) {
    const JsonValue *length = member(settings, SV_LIT("maxLineLength"));
    if (!length) return false;
    session->max_line_length = int_value(length);
    return true;
}

static void publish(void *context, StrView uri) {
    CLspSession *session = context;
    c_lsp_wire_publish_diagnostics(lsp_documents_get(&session->docs, uri), uri, session->max_line_length);
}

static bool sync_document(CLspSession *session, StrView method, const JsonValue *params) {
    const JsonValue *doc = member(params, SV_LIT("textDocument"));
    const StrView uri = string_value(member(doc, SV_LIT("uri")));
    if (sv_eq_cstr(method, "textDocument/didOpen")) {
        lsp_documents_set(&session->docs, uri, string_value(member(doc, SV_LIT("text"))));
    } else if (sv_eq_cstr(method, "textDocument/didChange")) {
        const JsonValue *changes = member(params, SV_LIT("contentChanges"));
        // Full sync: the last change carries the whole document.
        if (changes && changes->type == JSON_ARRAY && changes->len) {
            const JsonValue *last = &changes->items[changes->len - 1];
            lsp_documents_set(&session->docs, uri, string_value(member(last, SV_LIT("text"))));
        }
    } else if (sv_eq_cstr(method, "textDocument/didClose")) {
        lsp_documents_remove(&session->docs, uri);
        JsonValue diagnostics = {0};
        json_set_array(&diagnostics);
        c_lsp_wire_publish(uri, diagnostics);
        return true;
    } else {
        return false;
    }
    publish(session, uri);
    return true;
}

static void dispatch(void *context, StrView method, const JsonValue *id, const JsonValue *params) {
    CLspSession *session = context;
    if (sv_eq_cstr(method, "initialize")) {
        configure(session, member(params, SV_LIT("initializationOptions")));
        rpc_json_reply(id, capabilities());
    } else if (sv_eq_cstr(method, "shutdown")) {
        session->shutting_down = true;
        rpc_json_reply(id, (JsonValue){0});
    } else if (sv_eq_cstr(method, "exit")) {
        session->exit_code = session->shutting_down ? 0 : 1;
        session->running = false;
    } else if (sv_eq_cstr(method, "workspace/didChangeConfiguration")) {
        const JsonValue *settings = member(params, SV_LIT("settings"));
        if (configure(session, member(settings, SV_LIT("c")))) {
            lsp_documents_visit(&session->docs, session, publish);
        }
    } else if (sv_eq_cstr(method, "initialized") || sv_eq_cstr(method, "textDocument/didSave") ||
               sv_eq_cstr(method, "$/setTrace") || sync_document(session, method, params) || !id) {
        return;
    } else if (sv_eq_cstr(method, "textDocument/formatting")) {
        const CLspWireRequest request = read_request(params);
        rpc_json_reply(id, c_lsp_wire_formatting(lsp_documents_get(&session->docs, request.uri)));
    } else if (sv_eq_cstr(method, "textDocument/documentSymbol")) {
        const CLspWireRequest request = read_request(params);
        rpc_json_reply(id, c_lsp_wire_document_symbols(lsp_documents_get(&session->docs, request.uri)));
    } else if (sv_eq_cstr(method, "textDocument/foldingRange")) {
        CLspWireRequest request = read_request(params);
        rpc_json_reply(id, c_lsp_wire_folds(lsp_documents_get(&session->docs, request.uri)));
    } else if (sv_eq_cstr(method, "textDocument/completion")) {
        CLspWireRequest request = read_request(params);
        rpc_json_reply(id, c_lsp_wire_complete(lsp_documents_get(&session->docs, request.uri), request.uri,
                                               (CPos){request.line, request.col}));
    } else if (sv_eq_cstr(method, "textDocument/hover")) {
        CLspWireRequest request = read_request(params);
        rpc_json_reply(id, c_lsp_wire_hover(lsp_documents_get(&session->docs, request.uri),
                                            (CPos){request.line, request.col}));
    } else if (sv_eq_cstr(method, "textDocument/definition") ||
               sv_eq_cstr(method, "textDocument/declaration") ||
               sv_eq_cstr(method, "textDocument/typeDefinition") ||
               sv_eq_cstr(method, "textDocument/implementation")) {
        CLspWireRequest request = read_request(params);
        rpc_json_reply(id, c_lsp_wire_definition(lsp_documents_get(&session->docs, request.uri), request.uri,
                                                  (CPos){request.line, request.col}));
    } else if (sv_eq_cstr(method, "textDocument/signatureHelp")) {
        CLspWireRequest request = read_request(params);
        rpc_json_reply(id, c_lsp_wire_signature_help(lsp_documents_get(&session->docs, request.uri),
                                                     (CPos){request.line, request.col}));
    } else if (sv_eq_cstr(method, "completionItem/resolve")) {
        JsonValue result = {0};
        if (params) json_copy(&result, params);
        rpc_json_reply(id, result);
    } else {
        for (size_t i = 0; i < sizeof reference_queries / sizeof reference_queries[0]; i++) {
            if (!sv_eq_cstr(method, reference_queries[i].name)) continue;
            CLspWireRequest request = read_request(params);
            c_lsp_wire_reference_query(lsp_documents_get(&session->docs, request.uri), id, request.uri,
                                       (CPos){request.line, request.col}, reference_queries[i].method,
                                       request.include_declaration, request.new_name);
            return;
        }
        Str error = str_from(SV_LIT("Unsupported method: "));
        str_append(&error, method);
        rpc_json_reply_error(id, -32601, str_view(&error));
        str_free(&error);
    }
}

static bool running(void *context) {
    return ((const CLspSession *)context)->running;
}

static void receive(void *context, StrView body) {
    rpc_json_receive(body, context, dispatch);
}

int main(void) {
    CLspSession session = {.exit_code = 1, .running = true};
    lsp_documents_init(&session.docs);
    rpc_stdio_set_binary();
    rpc_stdio_run(&session, running, receive);
    lsp_documents_free(&session.docs);
    return session.exit_code;
}
