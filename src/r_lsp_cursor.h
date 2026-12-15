#ifndef MEP_R_LSP_CURSOR_H
#define MEP_R_LSP_CURSOR_H

#include "r_lsp_lex.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    Str callee, callee_package;
    StrView word, dollar_object, namespace_package;
    int word_start, arg_index;
    bool named_arg, in_comment, in_string, after_at;
} RCursorContext;

// The word, object, and package views borrow the source lines.
RCursorContext r_lsp_cursor_context(const StrView *lines, size_t count, int line, int col);
void r_lsp_cursor_context_free(RCursorContext *cursor);
StrList r_lsp_split_params(StrView params);
int r_lsp_active_param(size_t count, StrView last, int argument);

#ifdef __cplusplus
}
#endif
#endif
