#ifndef MEP_FISH_LSP_COMPLETION_H
#define MEP_FISH_LSP_COMPLETION_H

#include "fish_lsp_index.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct FishLspNativeCompletion {
    StrView label, detail, documentation;
    size_t start, end;
    int kind;
} FishLspNativeCompletion;

typedef void (*FishLspEmitCompletion)(void *ctx, FishLspNativeCompletion item);
void fish_lsp_complete(const FishLspIndex *index, StrView line, size_t col, size_t offset,
                       FishLspEmitCompletion emit, void *ctx);

#ifdef __cplusplus
}
#endif
#endif
