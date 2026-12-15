#ifndef MEP_LISP_LSP_COMPLETION_H
#define MEP_LISP_LSP_COMPLETION_H

#include "base/array.h"
#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum LispCompletionKind {
    LISP_COMPLETION_TEXT = 1,
    LISP_COMPLETION_METHOD = 2,
    LISP_COMPLETION_FUNCTION = 3,
    LISP_COMPLETION_VARIABLE = 6,
    LISP_COMPLETION_CLASS = 7,
    LISP_COMPLETION_KEYWORD = 14,
    LISP_COMPLETION_CONSTANT = 21,
    LISP_COMPLETION_TYPE_PARAMETER = 25,
} LispCompletionKind;

typedef struct LispDocumentCompletion {
    Str label, insert_text, detail, documentation;
    LispCompletionKind kind;
    int replace_start, replace_end;
} LispDocumentCompletion;

typedef ARRAY(LispDocumentCompletion) LispDocumentCompletions;

/** @brief Returns owned completion candidates at a byte position. Release with lisp_lsp_completions_free. */
LispDocumentCompletions lisp_lsp_completions(const StrView *lines, size_t count, int line, int col, StrView path);
void lisp_lsp_completions_free(LispDocumentCompletions *completions);

#ifdef __cplusplus
}
#endif
#endif
