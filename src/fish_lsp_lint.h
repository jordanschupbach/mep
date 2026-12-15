#ifndef MEP_FISH_LSP_LINT_H
#define MEP_FISH_LSP_LINT_H

#include "fish_parse_tree.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct FishLintArgument {
    StrView text;
    FishCheckRange range;
    bool plain;
} FishLintArgument;

typedef void (*FishLintEmit)(void *ctx, FishCheckRange range, int severity, const char *code,
                             StrView message, bool unnecessary);

const char *const *fish_lsp_subcommands(StrView command, size_t *count);
bool fish_lsp_reserved_function_name(StrView name);
void fish_lsp_lint_function(StrView name, FishCheckRange range, FishLintEmit emit, void *ctx);
void fish_lsp_lint_statement(StrView command, FishCheckRange range, const FishLintArgument *args,
                             size_t count, FishLintEmit emit, void *ctx);
void fish_lsp_lint_reachability(const FishParseTree *tree, FishCheckText source, FishLintEmit emit, void *ctx);

#ifdef __cplusplus
}
#endif
#endif
