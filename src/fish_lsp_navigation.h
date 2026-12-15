#ifndef MEP_FISH_LSP_NAVIGATION_H
#define MEP_FISH_LSP_NAVIGATION_H

#include "fish_lsp_index.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct FishLspNativeTarget {
    StrView name;
    FishCheckRange range;
    bool found, variable;
} FishLspNativeTarget;

typedef void (*FishLspEmitReference)(void *ctx, FishCheckRange range, bool definition);

const char *const *fish_lsp_known_variables(size_t *count);
bool fish_lsp_known_variable(StrView name);
const FishLspIndexedVariable *fish_lsp_variable_at(const FishLspIndex *index, size_t offset);
int fish_lsp_function_by_name(const FishLspIndex *index, StrView name);
FishLspNativeTarget fish_lsp_function_at(const FishLspIndex *index, size_t offset);

void fish_lsp_references(const FishLspIndex *index, size_t offset, bool definitions_only,
                         FishLspEmitReference emit, void *ctx);
FishLspNativeTarget fish_lsp_prepare_rename(const FishLspIndex *index, FishCheckText source, size_t offset);
/* Returns an owned error string, empty on success. */
Str fish_lsp_rename(const FishLspIndex *index, FishCheckText source, size_t offset, StrView new_name,
                    FishLspEmitReference emit, void *ctx);

#ifdef __cplusplus
}
#endif
#endif
