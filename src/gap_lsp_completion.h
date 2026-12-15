#ifndef MEP_GAP_LSP_COMPLETION_H
#define MEP_GAP_LSP_COMPLETION_H

#include "gap_lsp_bindings.h"
#include "gap_lsp_vocab.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef ARRAY(const GapVocabEntry *) GapVocabForms;

typedef struct GapNativeCompletion {
    StrView label, detail, documentation;
    int kind, start, end;
} GapNativeCompletion;

typedef int (*GapDefinedFunction)(const void *ctx, StrView name);

GapVocabForms gap_lsp_vocab_forms(StrView name);
Str gap_lsp_vocab_hover(StrView name);
void gap_lsp_complete(const GapNativeParse *parse, const GapBindings *bindings, StrView line, int row, int column,
                      GapDefinedFunction defined, const void *document,
                      void (*emit)(void *ctx, GapNativeCompletion item), void *ctx);

#ifdef __cplusplus
}
#endif
#endif
