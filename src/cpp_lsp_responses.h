#ifndef MEP_CPP_LSP_RESPONSES_H
#define MEP_CPP_LSP_RESPONSES_H

#include "cpp_lsp_file_diagnostics.h"
#include "cpp_lsp_dispatch.h"
#include "cpp_lsp_text.h"
#include "json.h"

#ifdef __cplusplus
extern "C" {
#endif

void cpp_lsp_publish_diagnostics(StrView uri, const CppDiagnosticRecords *diagnostics);
void cpp_lsp_reply_references(const JsonValue *id, CppLspMethod method,
                              CppLspRequest request, const CppLspRefResult *refs);
JsonValue cpp_lsp_symbols_response(const StrList *lines);
JsonValue cpp_lsp_folds_response(const StrList *lines);

typedef struct CppCompletionResponseItem {
    StrView label, insert_text, detail, documentation;
    int kind, replace_start, replace_end;
} CppCompletionResponseItem;

typedef CppCompletionResponseItem (*CppCompletionResponseRead)(const void *items, size_t i);

JsonValue cpp_lsp_completion_response(const void *items, size_t count, int line, CppCompletionResponseRead read);
JsonValue cpp_lsp_hover_response(StrView text, int line, int start, int end);
JsonValue cpp_lsp_definition_response(StrView uri, StrView path, CppPos pos);
JsonValue cpp_lsp_signature_response(StrView label, StrView doc, const StrView *params, size_t count,
                                     const StrView *param_docs, size_t doc_count, int active);

#ifdef __cplusplus
}
#endif
#endif
