#ifndef MEP_JULIA_LSP_OUTLINE_H
#define MEP_JULIA_LSP_OUTLINE_H

#include "julia_lsp_syntax.h"
#include "julia_lsp_wire.h"

#ifdef __cplusplus
extern "C" {
#endif

Str julia_lsp_docstring(const JuliaLspSyntax *syntax, StrView text, int node);
Str julia_lsp_signature_text(const JuliaLspSyntax *syntax, StrView text, int node);
JuliaWireSymbol *julia_lsp_collect_symbols(const JuliaLspSyntax *syntax, const JuliaLspSource *source,
                                          Arena *arena, size_t *count);

#ifdef __cplusplus
}
#endif
#endif
