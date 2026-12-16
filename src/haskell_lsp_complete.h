#ifndef MEP_HASKELL_LSP_COMPLETE_H
#define MEP_HASKELL_LSP_COMPLETE_H

#include "haskell_lsp_lookup.h"

typedef struct HaskellCompletion {
    Str label, detail, documentation;
    int kind, start, end;
} HaskellCompletion;

typedef ARRAY(HaskellCompletion) HaskellCompletions;

HaskellCompletions haskell_complete(HaskellLookup lookup, const HaskellTokens *tokens, StrView line, int row, int col);
void haskell_completions_free(HaskellCompletions *completions);

#endif
