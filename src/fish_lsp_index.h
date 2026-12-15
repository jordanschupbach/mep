#ifndef MEP_FISH_LSP_INDEX_H
#define MEP_FISH_LSP_INDEX_H

#include "fish_lsp_statement.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum FishLspDefKind {
    FISH_DEF_SET, FISH_DEF_FOR, FISH_DEF_READ, FISH_DEF_ARG, FISH_DEF_INHERIT, FISH_DEF_ARGPARSE,
} FishLspDefKind;

typedef struct FishLspIndexedFunction {
    FishLspFunction declaration;
    int parent;
} FishLspIndexedFunction;

typedef struct FishLspIndexedVariable {
    Str name;
    FishCheckRange range;
    FishLspDefKind kind;
    bool definition, global, local, renamable;
    int function, scope;
} FishLspIndexedVariable;

typedef struct FishLspIndexedStatement {
    FishLspStatement statement;
    int function;
} FishLspIndexedStatement;

typedef struct FishLspIndex {
    ARRAY(FishLspIndexedFunction) functions;
    ARRAY(FishLspIndexedVariable) variables;
    ARRAY(FishLspIndexedStatement) statements;
    FishParseRanges blocks, case_items;
} FishLspIndex;

/* Builds into a zero-initialized index. Source text must outlive the index. */
void fish_lsp_index_tree(const FishParseTree *tree, FishCheckText source, FishLspIndex *index);
void fish_lsp_index_free(FishLspIndex *index);

#ifdef __cplusplus
}
#endif
#endif
