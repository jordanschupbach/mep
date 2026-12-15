#include "cpp_lsp_documents.h"

static StrView string_value(const JsonValue *value) {
    return value && value->type == JSON_STRING ? str_view(&value->string) : (StrView){0};
}

StrView cpp_lsp_documents_sync(LspDocuments *documents, CppLspMethod method, const JsonValue *params) {
    const JsonValue *document = params ? json_object_get(params, SV_LIT("textDocument")) : NULL;
    const StrView uri = document ? string_value(json_object_get(document, SV_LIT("uri"))) : (StrView){0};
    if (method == CPP_LSP_OPEN) {
        lsp_documents_set(documents, uri, document ? string_value(json_object_get(document, SV_LIT("text"))) : (StrView){0});
    } else if (method == CPP_LSP_CHANGE) {
        const JsonValue *changes = params ? json_object_get(params, SV_LIT("contentChanges")) : NULL;
        if (changes && changes->type == JSON_ARRAY && changes->len) {
            const JsonValue *last = &changes->items[changes->len - 1];
            lsp_documents_set(documents, uri, string_value(json_object_get(last, SV_LIT("text"))));
        }
    } else if (method == CPP_LSP_CLOSE) {
        lsp_documents_remove(documents, uri);
    }
    return uri;
}
