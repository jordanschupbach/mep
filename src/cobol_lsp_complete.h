#ifndef MEP_COBOL_LSP_COMPLETE_H
#define MEP_COBOL_LSP_COMPLETE_H

#include "cobol_lsp_document.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum CobolLspCompletionKind {
    COBOL_LSP_COMPLETE_FUNCTION = 3, COBOL_LSP_COMPLETE_FIELD = 5, COBOL_LSP_COMPLETE_VARIABLE = 6,
    COBOL_LSP_COMPLETE_KEYWORD = 14, COBOL_LSP_COMPLETE_FILE = 17, COBOL_LSP_COMPLETE_CONSTANT = 21,
    COBOL_LSP_COMPLETE_STRUCT = 22,
} CobolLspCompletionKind;

typedef struct CobolLspCompletion {
    Str label, insert_text, detail, documentation;
    CobolLspCompletionKind kind;
    int replace_start, replace_end;
} CobolLspCompletion;
typedef ARRAY(CobolLspCompletion) CobolLspCompletionList;

CobolLspCompletionList cobol_lsp_completions(const CobolLspSourceDocument *doc, int line, int col);
void cobol_lsp_completions_free(CobolLspCompletionList *items);

#ifdef __cplusplus
}
#endif
#endif
