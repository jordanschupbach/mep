#ifndef MEP_R_LSP_COMPLETION_H
#define MEP_R_LSP_COMPLETION_H

#include "r_lsp_lex.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    Str label, insert_text, detail, documentation;
    int kind, replace_start, replace_end;
} RCompletion;

typedef ARRAY(RCompletion) RCompletions;

RCompletions r_lsp_completions(const StrView *lines, size_t count, int line, int col,
                              StrView directory, bool check_files);
void r_lsp_completions_free(RCompletions *items);

#ifdef __cplusplus
}
#endif
#endif
