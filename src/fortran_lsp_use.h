#ifndef MEP_FORTRAN_LSP_USE_H
#define MEP_FORTRAN_LSP_USE_H

#include "base/map.h"
#include "fortran_lsp_decl.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct FortranUseEntry {
    Str module;
    StrMap renamed;
    bool only;
} FortranUseEntry;

typedef ARRAY(FortranUseEntry) FortranUses;

typedef struct FortranUseEntity {
    FortranSpecialEntity entity;
    StrView original;
} FortranUseEntity;

typedef struct FortranUseDeclarationOps {
    bool (*known_local)(void *ctx, StrView module);
    void (*opaque)(void *ctx);
    void (*import_module)(void *ctx, StrView module);
    FortranUseEntity (*entity)(void *ctx, size_t index);
    void (*alias)(void *ctx, const FortranSpecialEntity *entity, StrView from);
} FortranUseDeclarationOps;

void fortran_use_declaration(FortranUses *uses, StrView module, bool only, bool intrinsic,
                             size_t count, const FortranUseDeclarationOps *ops, void *ctx);

void fortran_uses_free(FortranUses *uses);
void fortran_uses_add(FortranUses *uses, StrView module, bool only, size_t count, void *ctx,
                      FortranUseEntity (*entity)(void *ctx, size_t index),
                      void (*alias)(void *ctx, const FortranSpecialEntity *entity, StrView from));

#ifdef __cplusplus
}
#endif
#endif
