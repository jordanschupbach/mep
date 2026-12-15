#ifndef MEP_GAP_LSP_HOVER_H
#define MEP_GAP_LSP_HOVER_H

#include "gap_lsp_completion.h"
#include "gap_lsp_queries.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef StrView (*GapFunctionName)(const void *context, int function);

typedef struct GapNativeHover {
    GapNativeRange range;
    Str text;
} GapNativeHover;

GapNativeHover gap_lsp_hover(const GapNativeParse *parse, const GapBindings *bindings, uint32_t offset,
                             GapDefinedFunction defined, GapFunctionName function_name, const void *context);
GapNativeSignature gap_lsp_signature_help(const GapNativeParse *parse, uint32_t offset,
                                          GapDefinedFunction defined, const void *context);

#ifdef __cplusplus
}
#endif
#endif
