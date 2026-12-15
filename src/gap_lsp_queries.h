#ifndef MEP_GAP_LSP_QUERIES_H
#define MEP_GAP_LSP_QUERIES_H

#include "gap_lsp_navigation.h"
#include "gap_lsp_vocab.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct GapNativeFold {
    int start, end;
    bool comment;
} GapNativeFold;

typedef struct GapNativeSymbol {
    StrView name, detail;
    int kind;
    GapNativeRange range, selection;
} GapNativeSymbol;

void gap_lsp_symbols(const GapNativeParse *parse, void (*emit)(void *ctx, GapNativeSymbol symbol), void *ctx);
StrList gap_lsp_names_in_scope(const GapCursor *cursor, uint32_t offset);

typedef struct GapNativeSignature {
    Str label;
    Str documentation;
    StrList params;
    int active_param;
} GapNativeSignature;

void gap_lsp_folds(const GapNativeParse *parse, void (*emit)(void *ctx, GapNativeFold fold), void *ctx);
bool gap_lsp_call_site(const GapCursor *cursor, uint32_t offset, StrView *name, int *commas);
Str gap_lsp_param_list(const GapNativeParse *parse, int function);
StrView gap_lsp_signature_args(const GapVocabEntry *const *forms, size_t count, int commas);
GapNativeSignature gap_lsp_signature(StrView name, StrView args, int commas);
void gap_lsp_signature_free(GapNativeSignature *signature);

#ifdef __cplusplus
}
#endif
#endif
