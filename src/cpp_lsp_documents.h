#ifndef MEP_CPP_LSP_DOCUMENTS_H
#define MEP_CPP_LSP_DOCUMENTS_H

#include "lsp_documents.h"
#include "cpp_lsp_dispatch.h"

// Applies open, change, or close and returns the URI borrowed from params.
StrView cpp_lsp_documents_sync(LspDocuments *documents, CppLspMethod method, const JsonValue *params);

#endif
