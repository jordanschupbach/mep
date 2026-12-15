#ifndef MEP_RUBY_LSP_SUGGEST_H
#define MEP_RUBY_LSP_SUGGEST_H

#include "ruby_lsp_infer.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    Str label, detail, documentation;
    int kind, start, end;
} RubySuggestion;
typedef ARRAY(RubySuggestion) RubySuggestions;

RubySuggestions ruby_lsp_suggest(const RubyInferOps *doc, StrView line, size_t cursor, uint32_t offset,
                                StrView file, const StrView *extra, size_t extra_count);
void ruby_lsp_suggestions_free(RubySuggestions *suggestions);

#ifdef __cplusplus
}
#endif
#endif
