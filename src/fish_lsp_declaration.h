#ifndef MEP_FISH_LSP_DECLARATION_H
#define MEP_FISH_LSP_DECLARATION_H

#include "base/array.h"
#include "fish_parse_tree.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct FishLspWord {
    size_t start, len;
    FishCheckText raw;
    Str plain;
    bool is_plain;
} FishLspWord;

typedef ARRAY(FishLspWord) FishLspWords;

typedef struct FishLspFunction {
    Str name, description;
    FishCheckRange name_range, block;
    ARRAY(Str) args;
} FishLspFunction;

typedef enum FishLspHeaderBinding {
    FISH_HEADER_ARGUMENT,
    FISH_HEADER_INHERITED,
    FISH_HEADER_EVENT,
} FishLspHeaderBinding;

typedef void (*FishLspEmitHeaderBinding)(void *ctx, size_t start, FishCheckText word, FishLspHeaderBinding kind);

FishLspWords fish_lsp_argument_words(const FishParseTree *tree, FishCheckText source, int list, size_t base);
void fish_lsp_words_free(FishLspWords *words);
FishLspFunction fish_lsp_function_declaration(const FishParseTree *tree, FishCheckText source, int block,
                                             int header, size_t base, FishLspEmitHeaderBinding emit, void *ctx);
void fish_lsp_function_free(FishLspFunction *function);

#ifdef __cplusplus
}
#endif
#endif
