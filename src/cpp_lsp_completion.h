#ifndef MEP_CPP_LSP_COMPLETION_H
#define MEP_CPP_LSP_COMPLETION_H

#include "cpp_lsp_completion_kind.h"
#include "cpp_lsp_lookup.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct CppIndexCompletion {
    // Completion inserts the label verbatim.
    Str label, detail, documentation;
    CppLspKind kind;
    int replace_start, replace_end;
} CppIndexCompletion;
typedef ARRAY(CppIndexCompletion) CppIndexCompletions;

CppIndexCompletions cpp_index_complete_at(const CppIndexData *index, StrView source, int line, int col,
                                          const CppIndexOptions *options);
void cpp_index_free_completions(CppIndexCompletions *items);

#ifdef __cplusplus
}
#endif

#endif
