#ifndef MEP_JULIA_LSP_FOLDS_H
#define MEP_JULIA_LSP_FOLDS_H

#include "julia_lsp_syntax.h"
#include "julia_lsp_wire.h"

#ifdef __cplusplus
extern "C" {
#endif

JuliaWireFold *julia_lsp_collect_folds(const JuliaLspSyntax *syntax, const JuliaLspSource *source,
                                     Arena *arena, size_t *count);

#ifdef __cplusplus
}
#endif
#endif
