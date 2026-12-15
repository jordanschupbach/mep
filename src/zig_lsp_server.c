#include <limits.h>

#include "rpc_json.h"
#include "rpc_stdio.h"
#include "zig_lsp_entry.h"
#include "zig_lsp_protocol.h"
#include "zig_lsp_text.h"

typedef struct ZigLspServer {
    ZigLspSession session;
    ZigLspDocuments documents;
} ZigLspServer;

static const JsonValue *get(const JsonValue *object, StrView key) {
    return object ? json_object_get(object, key) : NULL;
}

static StrView read_text(const JsonValue *value) {
    return value && value->type == JSON_STRING ? str_view(&value->string) : SV_LIT("");
}

static int read_position(const JsonValue *value) {
    if (!value || value->type != JSON_NUMBER) return 0;
    double number = value->number;
    return number > (double)INT_MIN - 1 && number < (double)INT_MAX + 1 ? (int)number : INT_MIN;
}

static void destroy_document(void *document) {
    zig_lsp_source_free(document);
}

static void set_document(void *context, StrView uri, StrView text) {
    ZigLspServer *server = context;
    ZigLspLines lines = zig_lsp_split_lines(text);
    ZigLspSource *source = zig_lsp_source_create(lines.items, lines.len);
    array_free(&lines);
    zig_lsp_documents_set(&server->documents, uri, source);
}

static ZigLspSource *document(ZigLspServer *server, StrView uri) {
    ZigLspSource *source = zig_lsp_documents_get(&server->documents, uri);
    if (source) return source;
    set_document(server, uri, SV_LIT(""));
    return zig_lsp_documents_get(&server->documents, uri);
}

static void publish_document(void *context, StrView uri) {
    document(context, uri);
    JsonValue diagnostics = {0};
    json_set_array(&diagnostics);
    zig_lsp_publish_diagnostics(uri, diagnostics);
}

static void close_document(void *context, StrView uri) {
    ZigLspServer *server = context;
    zig_lsp_documents_remove(&server->documents, uri);
}

static void complete(const ZigLspSource *source, const JsonValue *position, const JsonValue *id) {
    int line = read_position(get(position, SV_LIT("line")));
    int column = read_position(get(position, SV_LIT("character")));
    ZigLspWords words = zig_lsp_complete_words(source, line, column);
    JsonValue result = zig_lsp_completion_list();
    for (size_t i = 0; i < words.words.len; i++) {
        StrView word = words.words.items[i];
        zig_lsp_add_completion(&result, i, word, word, 1, SV_LIT(""), SV_LIT(""),
                               line, words.replace_start, words.replace_end);
    }
    array_free(&words.words);
    rpc_json_reply(id, result);
}

static void format(const ZigLspSource *source, const JsonValue *id) {
    size_t count;
    const StrView *lines = zig_lsp_source_lines(source, &count);
    ZigLspFormatEdit edit = zig_lsp_format_lines(lines, count, 100);
    if (edit.ok) {
        JsonValue result = {0};
        json_set_array(&result);
        if (edit.changed) {
            ZigLspWireRange range = {0, 0, edit.end_line, edit.end_column};
            zig_lsp_add_text_edit(&result, range, str_view(&edit.text));
        }
        rpc_json_reply(id, result);
    } else {
        rpc_json_reply_error(id, -32803, str_view(&edit.error));
    }
    zig_lsp_format_edit_free(&edit);
}

static void request(void *context, ZigLspMethod method, const JsonValue *id, const JsonValue *params) {
    StrView uri = read_text(get(get(params, SV_LIT("textDocument")), SV_LIT("uri")));
    const ZigLspSource *source = document(context, uri);
    if (method == ZIG_LSP_COMPLETION) complete(source, get(params, SV_LIT("position")), id);
    else if (method == ZIG_LSP_FORMATTING || method == ZIG_LSP_RANGE_FORMATTING) format(source, id);
}

static bool running(void *context) {
    return ((ZigLspServer *)context)->session.running;
}

static void receive(void *context, StrView body) {
    static const ZigLspHandlers handlers = {set_document, publish_document, close_document, request};
    ZigLspServer *server = context;
    zig_lsp_receive(&server->session, &handlers, server, body);
}

int zig_lsp_run_server(void) {
    ZigLspServer server = {.session = {true, false, 1}};
    zig_lsp_documents_init(&server.documents, destroy_document);
    rpc_stdio_run(&server, running, receive);
    zig_lsp_documents_free(&server.documents);
    return server.session.exit_code;
}
