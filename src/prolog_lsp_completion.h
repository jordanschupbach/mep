#ifndef MEP_PROLOG_LSP_COMPLETION_H
#define MEP_PROLOG_LSP_COMPLETION_H

#include "prolog_lsp_resolve.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    Str label, insert_text, detail, documentation;
    int kind, replace_start, replace_end;
} PrologCompletion;
typedef ARRAY(PrologCompletion) PrologCompletions;

typedef void (*PrologLibraryNames)(StrList *names);

PrologCompletions prolog_lsp_complete(const PrologLspDocument *doc, int line, int col,
                                      PrologModuleLoader load_module, PrologLibraryNames library_names);
void prolog_lsp_completions_free(PrologCompletions *items);

#ifdef __cplusplus
}
#endif
#endif
