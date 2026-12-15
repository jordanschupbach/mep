#ifndef MEP_FISH_LSP_BINDINGS_H
#define MEP_FISH_LSP_BINDINGS_H

#include "fish_parse_check.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct FishLspBinding {
    StrView name;
    int function;
    bool definition, explicit_global, explicit_local, set_definition;
} FishLspBinding;

/* Writes a function index or -1 (file scope) per occurrence. */
void fish_lsp_resolve_scopes(const FishLspBinding *bindings, size_t count, int *scopes);

typedef void (*FishLspVariable)(void *ctx, size_t start, size_t len);
void fish_lsp_scan_variables(FishCheckText word, const FishCheckRange *substitutions, size_t count,
                             FishLspVariable emit, void *ctx);
size_t fish_lsp_variable_name_length(FishCheckText word);

#ifdef __cplusplus
}
#endif
#endif
