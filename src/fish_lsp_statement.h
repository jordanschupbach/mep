#ifndef MEP_FISH_LSP_STATEMENT_H
#define MEP_FISH_LSP_STATEMENT_H

#include "fish_lsp_declaration.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct FishLspStatement {
    Str command;
    FishCheckRange command_range;
    size_t start, end;
    FishLspWords arguments;
    bool found, plain;
} FishLspStatement;

typedef enum FishLspStatementBindingKind {
    FISH_STATEMENT_SET, FISH_STATEMENT_READ, FISH_STATEMENT_ARGPARSE,
} FishLspStatementBindingKind;

typedef struct FishLspStatementBinding {
    StrView name;
    FishCheckRange range;
    FishLspStatementBindingKind kind;
    bool definition, global, local, renamable;
} FishLspStatementBinding;

typedef void (*FishLspEmitStatementBinding)(void *ctx, FishLspStatementBinding binding);

FishLspStatement fish_lsp_statement(const FishParseTree *tree, FishCheckText source, int node, size_t base);
void fish_lsp_statement_bindings(const FishLspStatement *statement, FishLspEmitStatementBinding emit, void *ctx);
void fish_lsp_statement_free(FishLspStatement *statement);

#ifdef __cplusplus
}
#endif
#endif
