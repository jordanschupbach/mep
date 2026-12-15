#ifndef MEP_RUBY_LSP_CURSOR_H
#define MEP_RUBY_LSP_CURSOR_H

#include "ruby_lsp_source.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    StrList nesting;
    TSNode method;
    bool self_meta, in_method;
} RubyCursorContext;

typedef struct {
    StrView receiver, name, keyword;
    int commas;
    bool found;
} RubyCallSite;

RubyCursorContext ruby_lsp_cursor_context(StrView source, TSNode root, uint32_t at);
TSNode ruby_lsp_cursor_word(TSNode root, uint32_t at);
StrView ruby_lsp_receiver_text(StrView line, size_t end);
RubyCallSite ruby_lsp_find_call(StrView source, size_t start, size_t at);
int ruby_lsp_active_parameter(const RubyParamView *params, size_t count, int commas, StrView keyword);

#ifdef __cplusplus
}
#endif
#endif
