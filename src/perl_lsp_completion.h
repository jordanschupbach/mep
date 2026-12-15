#ifndef MEP_PERL_LSP_COMPLETION_H
#define MEP_PERL_LSP_COMPLETION_H

#include "perl_lsp_type.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    const char *name, *sig, *doc;
} PerlLspBuiltin;

const PerlLspBuiltin *perl_lsp_find_builtin(StrView name);

typedef enum {
    PERL_COMPLETION_TEXT = 1,
    PERL_COMPLETION_METHOD = 2,
    PERL_COMPLETION_FUNCTION = 3,
    PERL_COMPLETION_CONSTRUCTOR = 4,
    PERL_COMPLETION_VARIABLE = 6,
    PERL_COMPLETION_MODULE = 9,
    PERL_COMPLETION_KEYWORD = 14,
    PERL_COMPLETION_CONSTANT = 21,
} PerlCompletionKind;

typedef struct {
    Str label, detail, documentation;
    PerlCompletionKind kind;
    int replace_start, replace_end;
} PerlCompletion;

typedef ARRAY(PerlCompletion) PerlCompletions;

/* Recent rows include the request row as their final entry. */
PerlCompletions perl_lsp_completions(const PerlLspTypeContext *ctx, const TSTree *tree, StrView source,
                                    const StrView *rows, size_t row_count, size_t total_lines, int line, int column);
void perl_lsp_completions_free(PerlCompletions *items);

#ifdef __cplusplus
}
#endif
#endif
