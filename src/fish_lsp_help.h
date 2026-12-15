#ifndef MEP_FISH_LSP_HELP_H
#define MEP_FISH_LSP_HELP_H

#include "fish_lsp_index.h"
#include "fish_lsp_source.h"
#include "fish_lsp_vocab.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef ARRAY(StrView) FishLspLineWords;
typedef struct FishLspNativeHover {
    bool found;
    FishCheckRange range;
    Str text;
} FishLspNativeHover;

typedef struct FishLspNativeSignature {
    bool found;
    Str label;
    ARRAY(Str) params;
    Str documentation;
    int active_param;
} FishLspNativeSignature;

FishLspLineWords fish_lsp_words_before(StrView line, size_t col, bool *at_command);
bool fish_lsp_name_byte(char c);
const char *const *fish_lsp_keywords(size_t *count);
Str fish_lsp_function_signature(const FishLspFunction *function);
FishLspNativeHover fish_lsp_hover(const FishLspIndex *index, FishLspSourceView source,
                                  const StrView *lines, size_t line_count, size_t offset);
FishLspNativeSignature fish_lsp_signature(const FishLspIndex *index, StrView line, size_t col);
void fish_lsp_signature_free(FishLspNativeSignature *signature);

#ifdef __cplusplus
}
#endif
#endif
