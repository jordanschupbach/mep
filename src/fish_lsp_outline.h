#ifndef MEP_FISH_LSP_OUTLINE_H
#define MEP_FISH_LSP_OUTLINE_H

#include "fish_lsp_index.h"
#include "fish_lsp_source.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct FishLspNativeSymbol {
    StrView name, detail;
    FishCheckRange range, selection;
    int kind, parent;
} FishLspNativeSymbol;

typedef void (*FishLspEmitSymbol)(void *ctx, FishLspNativeSymbol symbol);
typedef void (*FishLspEmitFold)(void *ctx, int start, int end, bool comment);

void fish_lsp_symbols(const FishLspIndex *index, FishLspEmitSymbol emit, void *ctx);
void fish_lsp_folds(const FishLspIndex *index, const FishParseTree *tree, FishLspSourceView source,
                   FishLspEmitFold emit, void *ctx);

#ifdef __cplusplus
}
#endif
#endif
