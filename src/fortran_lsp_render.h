#ifndef MEP_FORTRAN_LSP_RENDER_H
#define MEP_FORTRAN_LSP_RENDER_H

#include "fortran_lsp_decl.h"
#include "fortran_lsp_members.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct FortranRenderSymbol {
    FortranSymbolKind kind;
    StrView name, spelling, type, prefix, detail, from, result, pass, target;
    uint32_t attrs;
    bool array;
    const void *ctx;
    size_t dummy_count, specific_count;
    StrView (*dummy)(const void *ctx, size_t index);
    StrView (*specific)(const void *ctx, size_t index);
} FortranRenderSymbol;

const char *fortran_symbol_kind_word(FortranSymbolKind kind);
Str fortran_render_symbol(const FortranRenderSymbol *symbol);
Str fortran_render_declaration(const FortranRenderSymbol *symbol, StrView line, size_t end_column);
Str fortran_render_procedure(const FortranRenderSymbol *symbol);
Str fortran_render_binding(const FortranRenderSymbol *symbol);
Str fortran_render_intrinsic_hover(StrView word);

typedef struct FortranRenderTarget {
    FortranRenderSymbol symbol;
    StrView line, extends;
    size_t end_column;
    int unit;
    bool declared;
} FortranRenderTarget;

typedef struct FortranRenderOps {
    const FortranMembersOps *members;
    FortranRenderTarget (*target)(FortranLookupTarget target);
} FortranRenderOps;

Str fortran_render_target(const FortranRenderOps *ops, FortranLookupTarget target, bool one_line);
int fortran_render_completion_kind(FortranSymbolKind kind);

#ifdef __cplusplus
}
#endif
#endif
