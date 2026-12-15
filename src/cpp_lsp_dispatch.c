#include "cpp_lsp_dispatch.h"

#include <limits.h>

#include "rpc_json.h"
#include "rpc_stdio.h"

typedef struct CppLspSession {
    void *context;
    CppLspHandleMethod handle;
    bool running, shutting_down;
    int exit_code;
} CppLspSession;

typedef struct MethodEntry {
    const char *name;
    CppLspMethod method;
    bool request_only;
} MethodEntry;

static const MethodEntry methods[] = {
    {"initialize", CPP_LSP_INITIALIZE, false},
    {"workspace/didChangeConfiguration", CPP_LSP_CONFIGURE, false},
    {"textDocument/didOpen", CPP_LSP_OPEN, false},
    {"textDocument/didChange", CPP_LSP_CHANGE, false},
    {"textDocument/didClose", CPP_LSP_CLOSE, false},
    {"textDocument/completion", CPP_LSP_COMPLETION, true},
    {"textDocument/hover", CPP_LSP_HOVER, true},
    {"textDocument/documentSymbol", CPP_LSP_SYMBOLS, true},
    {"textDocument/foldingRange", CPP_LSP_FOLDS, true},
    {"textDocument/definition", CPP_LSP_DEFINITION, true},
    {"textDocument/declaration", CPP_LSP_DEFINITION, true},
    {"textDocument/typeDefinition", CPP_LSP_DEFINITION, true},
    {"textDocument/implementation", CPP_LSP_DEFINITION, true},
    {"textDocument/references", CPP_LSP_REFERENCES, true},
    {"textDocument/documentHighlight", CPP_LSP_HIGHLIGHTS, true},
    {"textDocument/prepareRename", CPP_LSP_PREPARE_RENAME, true},
    {"textDocument/rename", CPP_LSP_RENAME, true},
    {"textDocument/signatureHelp", CPP_LSP_SIGNATURE, true},
};

static void dispatch(void *context, StrView method, const JsonValue *id, const JsonValue *params) {
    CppLspSession *session = context;
    if (sv_eq_cstr(method, "shutdown")) {
        session->shutting_down = true;
        rpc_json_reply(id, (JsonValue){0});
        return;
    }
    if (sv_eq_cstr(method, "exit")) {
        session->exit_code = session->shutting_down ? 0 : 1;
        session->running = false;
        return;
    }
    if (sv_eq_cstr(method, "initialized") || sv_eq_cstr(method, "textDocument/didSave") ||
        sv_eq_cstr(method, "$/setTrace")) return;

    for (size_t i = 0; i < sizeof methods / sizeof methods[0]; i++) {
        const MethodEntry *entry = &methods[i];
        if (!sv_eq_cstr(method, entry->name)) continue;
        if (id || !entry->request_only) session->handle(session->context, entry->method, id, params);
        return;
    }
    if (!id) return;
    if (sv_eq_cstr(method, "completionItem/resolve")) {
        JsonValue result = {0};
        if (params) json_copy(&result, params);
        rpc_json_reply(id, result);
        return;
    }
    Str error = str_from(SV_LIT("Unsupported method: "));
    str_append(&error, method);
    rpc_json_reply_error(id, -32601, str_view(&error));
    str_free(&error);
}

static bool running(void *context) {
    return ((const CppLspSession *)context)->running;
}

static void receive(void *context, StrView body) {
    rpc_json_receive(body, context, dispatch);
}

int cpp_lsp_serve(void *context, CppLspHandleMethod handle) {
    CppLspSession session = {.context = context, .handle = handle, .running = true, .exit_code = 1};
    rpc_stdio_set_binary();
    rpc_stdio_run(&session, running, receive);
    return session.exit_code;
}

static const JsonValue *member(const JsonValue *value, StrView name) {
    return value ? json_object_get(value, name) : NULL;
}

static StrView string_value(const JsonValue *value) {
    return value && value->type == JSON_STRING ? str_view(&value->string) : (StrView){0};
}

static int int_value(const JsonValue *value) {
    if (!value || value->type != JSON_NUMBER) return 0;
    const double number = value->number;
    return number > (double)INT_MIN - 1 && number < (double)INT_MAX + 1 ? (int)number : INT_MIN;
}

CppLspRequest cpp_lsp_read_request(const JsonValue *params) {
    const JsonValue *doc = member(params, SV_LIT("textDocument"));
    const JsonValue *pos = member(params, SV_LIT("position"));
    const JsonValue *context = member(params, SV_LIT("context"));
    const JsonValue *include = member(context, SV_LIT("includeDeclaration"));
    return (CppLspRequest){
        .uri = string_value(member(doc, SV_LIT("uri"))),
        .new_name = string_value(member(params, SV_LIT("newName"))),
        .line = int_value(member(pos, SV_LIT("line"))),
        .col = int_value(member(pos, SV_LIT("character"))),
        .include_declaration = !context || context->type != JSON_OBJECT ||
                               (include && include->type == JSON_BOOL && include->boolean),
    };
}

static bool replace_settings_list(StrList *out, const JsonValue *value) {
    if (!value || value->type != JSON_ARRAY) return false;
    strlist_free(out);
    for (size_t i = 0; i < value->len; i++) {
        const JsonValue *item = &value->items[i];
        strlist_push(out, item->type == JSON_STRING ? str_view(&item->string) : (StrView){0});
    }
    return true;
}

bool cpp_lsp_read_settings(CppLspSettings *settings, const JsonValue *value) {
    if (!value || value->type != JSON_OBJECT) return false;
    bool changed = false;
    const JsonValue *length = json_object_get(value, SV_LIT("maxLineLength"));
    if (length) {
        const int columns = int_value(length);
        changed = columns != settings->max_line_length;
        settings->max_line_length = columns;
    }
    const bool defines = replace_settings_list(&settings->defines, json_object_get(value, SV_LIT("defines")));
    const bool includes = replace_settings_list(&settings->include_dirs, json_object_get(value, SV_LIT("includeDirs")));
    return changed || defines || includes;
}

void cpp_lsp_free_settings(CppLspSettings *settings) {
    strlist_free(&settings->defines);
    strlist_free(&settings->include_dirs);
}

JsonValue cpp_lsp_capabilities(void) {
    JsonValue result = {0};
    JsonValue *caps = json_object_set(&result, SV_LIT("capabilities"));
    json_set_string(json_object_set(caps, SV_LIT("positionEncoding")), SV_LIT("utf-8"));
    JsonValue *sync = json_object_set(caps, SV_LIT("textDocumentSync"));
    json_set_bool(json_object_set(sync, SV_LIT("openClose")), true);
    json_set_number(json_object_set(sync, SV_LIT("change")), 1);

    JsonValue *completion = json_object_set(caps, SV_LIT("completionProvider"));
    json_set_bool(json_object_set(completion, SV_LIT("resolveProvider")), false);
    JsonValue *triggers = json_object_set(completion, SV_LIT("triggerCharacters"));
    const char *const completion_triggers[] = {".", ">", ":", "#", "<", "\""};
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
    JsonValue *rename_options = json_object_set(caps, SV_LIT("renameProvider"));
    json_set_bool(json_object_set(rename_options, SV_LIT("prepareProvider")), true);

    JsonValue *info = json_object_set(&result, SV_LIT("serverInfo"));
    json_set_string(json_object_set(info, SV_LIT("name")), SV_LIT("mep-cpp-lsp"));
    json_set_string(json_object_set(info, SV_LIT("version")), SV_LIT("1"));
    return result;
}
