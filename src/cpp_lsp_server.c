#include "cpp_lsp_server_analysis.h"

#include "cpp_lsp_documents.h"
#include "cpp_lsp_header.h"
#include "cpp_lsp_responses.h"
#include "rpc_json.h"

typedef struct CppLspServer {
    LspDocuments documents;
    CppLspSettings settings;
    CppCompileDbCache compile_cache;
    CppIndexHeaderCache header_cache;
} CppLspServer;

static void publish(void *context, StrView uri) {
    CppLspServer *server = context;
    CppServerOptions options = cpp_lsp_server_options(&server->compile_cache, &server->settings, uri);
    cpp_lsp_server_publish(&options, &server->header_cache, uri, lsp_documents_get(&server->documents, uri));
    cpp_lsp_server_options_free(&options);
}

static const JsonValue *member(const JsonValue *object, StrView key) {
    return object ? json_object_get(object, key) : NULL;
}

static void handle(void *context, CppLspMethod method, const JsonValue *id, const JsonValue *params) {
    CppLspServer *server = context;
    switch (method) {
        case CPP_LSP_INITIALIZE:
            cpp_lsp_read_settings(&server->settings, member(params, SV_LIT("initializationOptions")));
            rpc_json_reply(id, cpp_lsp_capabilities());
            return;
        case CPP_LSP_CONFIGURE:
            if (cpp_lsp_read_settings(&server->settings, member(member(params, SV_LIT("settings")), SV_LIT("cpp")))) {
                lsp_documents_visit(&server->documents, server, publish);
            }
            return;
        case CPP_LSP_OPEN:
        case CPP_LSP_CHANGE:
            publish(server, cpp_lsp_documents_sync(&server->documents, method, params));
            return;
        case CPP_LSP_CLOSE:
            cpp_lsp_publish_diagnostics(cpp_lsp_documents_sync(&server->documents, method, params), NULL);
            return;
        default:
            break;
    }

    const CppLspRequest request = cpp_lsp_read_request(params);
    const StrList *lines = lsp_documents_get(&server->documents, request.uri);
    switch (method) {
        case CPP_LSP_SYMBOLS:
            rpc_json_reply(id, cpp_lsp_symbols_response(lines));
            break;
        case CPP_LSP_FOLDS:
            rpc_json_reply(id, cpp_lsp_folds_response(lines));
            break;
        case CPP_LSP_REFERENCES:
        case CPP_LSP_HIGHLIGHTS:
        case CPP_LSP_PREPARE_RENAME:
        case CPP_LSP_RENAME:
            cpp_lsp_server_analyze(NULL, NULL, id, method, request, lines);
            break;
        default: {
            CppServerOptions options = cpp_lsp_server_options(&server->compile_cache, &server->settings, request.uri);
            cpp_lsp_server_analyze(&options, &server->header_cache, id, method, request, lines);
            cpp_lsp_server_options_free(&options);
            break;
        }
    }
}

static void destroy_header(void *header) {
    cpp_lsp_free_header(header);
}

int main(void) {
    CppLspServer server = {0};
    lsp_documents_init(&server.documents);
    cpp_lsp_compile_cache_init(&server.compile_cache);
    cpp_index_header_cache_init(&server.header_cache, destroy_header);
    const int code = cpp_lsp_serve(&server, handle);
    cpp_index_header_cache_free(&server.header_cache);
    cpp_lsp_compile_cache_free(&server.compile_cache);
    cpp_lsp_free_settings(&server.settings);
    lsp_documents_free(&server.documents);
    return code;
}
