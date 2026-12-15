#ifndef MEP_CRYSTAL_LSP_OUTLINE_H
#define MEP_CRYSTAL_LSP_OUTLINE_H

#include "crystal_lsp_diagnostics.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    StrView kind, name, owner, detail;
    CrystalDiagRange range, selection;
    int parent;
    bool class_method;
} CrystalOutlineDefinition;

typedef struct {
    StrView name, detail;
    int kind, parent;
    CrystalDiagRange range, selection;
} CrystalOutlineSymbol;

typedef CrystalOutlineDefinition (*CrystalOutlineRead)(const void* context, size_t index);
typedef void (*CrystalOutlineEmit)(void* context, CrystalOutlineSymbol symbol);
/* The views supplied to emit are valid for that call. */
void crystal_lsp_document_outline(const StrList* lines, CrystalOutlineEmit emit, void* context);
void crystal_lsp_outline(size_t count, CrystalOutlineRead read, CrystalOutlineEmit emit, void* context);

#ifdef __cplusplus
}
#endif

#endif
