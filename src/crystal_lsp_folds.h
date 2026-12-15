#ifndef MEP_CRYSTAL_LSP_FOLDS_H
#define MEP_CRYSTAL_LSP_FOLDS_H

#include "base/str.h"
#include "crystal_ast_storage.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    CrystalNodeKind kind;
    bool ternary;
} CrystalFoldNode;

typedef void (*CrystalFoldVisit)(void* context, const void* node);
typedef void (*CrystalFoldEmit)(void* context, int start, int end, bool comment);
typedef struct {
    StrView (*line)(const void* context, size_t index);
    CrystalFoldNode (*node)(const void* node);
    void (*range)(const void* context, const void* node, int* start, int* end);
    void (*children)(const void* node, CrystalFoldVisit visit, void* context);
    CrystalFoldEmit emit;
} CrystalFoldOps;

void crystal_lsp_document_folds(const StrList* lines, CrystalFoldEmit emit, void* context);
void crystal_lsp_folds(const void* root, int line_count, const CrystalFoldOps* ops, void* context);

#ifdef __cplusplus
}
#endif

#endif
