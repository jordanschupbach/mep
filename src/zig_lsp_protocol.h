#ifndef MEP_ZIG_LSP_PROTOCOL_H
#define MEP_ZIG_LSP_PROTOCOL_H

#include "json.h"
#include "base/map.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum ZigLspMethod {
    ZIG_LSP_UNKNOWN,
    ZIG_LSP_IGNORE,
    ZIG_LSP_INITIALIZE,
    ZIG_LSP_SHUTDOWN,
    ZIG_LSP_EXIT,
    ZIG_LSP_INITIALIZED,
    ZIG_LSP_DID_CHANGE_CONFIGURATION,
    ZIG_LSP_SET_TRACE,
    ZIG_LSP_DID_SAVE,
    ZIG_LSP_DID_OPEN,
    ZIG_LSP_DID_CHANGE,
    ZIG_LSP_DID_CLOSE,
    ZIG_LSP_COMPLETION,
    ZIG_LSP_HOVER,
    ZIG_LSP_DOCUMENT_SYMBOL,
    ZIG_LSP_FOLDING_RANGE,
    ZIG_LSP_DEFINITION,
    ZIG_LSP_REFERENCES,
    ZIG_LSP_DOCUMENT_HIGHLIGHT,
    ZIG_LSP_SIGNATURE_HELP,
    ZIG_LSP_PREPARE_RENAME,
    ZIG_LSP_RENAME,
    ZIG_LSP_FORMATTING,
    ZIG_LSP_RANGE_FORMATTING,
    ZIG_LSP_RESOLVE,
} ZigLspMethod;

typedef struct ZigLspDocuments {
    StrMap entries;
    void (*destroy)(void *document);
} ZigLspDocuments;

void zig_lsp_documents_init(ZigLspDocuments *documents, void (*destroy)(void *document));
void zig_lsp_documents_free(ZigLspDocuments *documents);
void *zig_lsp_documents_get(const ZigLspDocuments *documents, StrView uri);
void zig_lsp_documents_set(ZigLspDocuments *documents, StrView uri, void *document);
void zig_lsp_documents_remove(ZigLspDocuments *documents, StrView uri);

typedef struct ZigLspSession {
    bool running;
    bool shutting_down;
    int exit_code;
} ZigLspSession;

JsonValue zig_lsp_capabilities(void);
JsonValue zig_lsp_completion_list(void);
void zig_lsp_add_completion(JsonValue *list, size_t index, StrView label, StrView text, int kind,
                            StrView detail, StrView documentation, int line, int start, int end);
typedef struct ZigLspWireRange {
    int line, column, end_line, end_column;
} ZigLspWireRange;

void zig_lsp_add_text_edit(JsonValue *edits, ZigLspWireRange range, StrView text);
void zig_lsp_publish_diagnostics(StrView uri, JsonValue diagnostics);

typedef struct ZigLspHandlers {
    void (*set_document)(void *context, StrView uri, StrView text);
    void (*publish_document)(void *context, StrView uri);
    void (*close_document)(void *context, StrView uri);
    void (*request)(void *context, ZigLspMethod method, const JsonValue *id, const JsonValue *params);
} ZigLspHandlers;

void zig_lsp_receive(ZigLspSession *session, const ZigLspHandlers *handlers, void *context, StrView body);

#ifdef __cplusplus
}
#endif
#endif
