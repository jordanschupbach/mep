#ifndef MEP_LSP_DOCUMENTS_H
#define MEP_LSP_DOCUMENTS_H

#include "base/map.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct LspDocuments {
    StrMap entries;
} LspDocuments;

typedef void (*LspVisitDocument)(void *context, StrView uri);

void lsp_documents_init(LspDocuments *documents);
void lsp_documents_free(LspDocuments *documents);

// Splits full text into owned lines, retaining the final line and stripping trailing CRs.
StrList lsp_document_lines(StrView text);
void lsp_documents_set(LspDocuments *documents, StrView uri, StrView text);
void lsp_documents_remove(LspDocuments *documents, StrView uri);
const StrList *lsp_documents_get(const LspDocuments *documents, StrView uri);
void lsp_documents_visit(const LspDocuments *documents, void *context, LspVisitDocument visit);

#ifdef __cplusplus
}
#endif
#endif
