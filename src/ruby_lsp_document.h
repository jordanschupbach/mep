#ifndef MEP_RUBY_LSP_DOCUMENT_H
#define MEP_RUBY_LSP_DOCUMENT_H
#include "ruby_lsp_target.h"
#include "ruby_lsp_outline.h"
#include "ruby_lsp_suggest.h"
#ifdef __cplusplus
extern "C" {
#endif

typedef struct RubyNativeDocument RubyNativeDocument;

RubyNativeDocument *ruby_lsp_document_new(const StrView *lines, size_t count, StrView path);
void ruby_lsp_document_free(RubyNativeDocument *doc);
RubyInferOps ruby_document_infer(const RubyNativeDocument *doc);
StrView ruby_document_path(const RubyNativeDocument *doc);
const StrView *ruby_document_lines(const RubyNativeDocument *doc, size_t *count);
uint32_t ruby_document_offset(const RubyNativeDocument *doc, int line, int col);
RubyTarget ruby_document_target(const RubyNativeDocument *doc, int line, int col);
RubySourceDiagnostics ruby_document_diagnostics(const RubyNativeDocument *doc);
RubyOutline ruby_document_outline(const RubyNativeDocument *doc);
RubySuggestions ruby_document_completions(const RubyNativeDocument *doc, int line, int col);

#ifdef __cplusplus
}
#endif
#endif
