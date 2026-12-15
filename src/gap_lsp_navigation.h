#ifndef MEP_GAP_LSP_NAVIGATION_H
#define MEP_GAP_LSP_NAVIGATION_H

#include "gap_lsp_bindings.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct GapNativeRange {
    int line, col, end_line, end_col;
} GapNativeRange;

typedef struct GapNativeRenameTarget {
    bool found;
    GapNativeRange range;
    StrView placeholder;
} GapNativeRenameTarget;

typedef void (*GapRangeEmit)(void *ctx, GapNativeRange range);
typedef void (*GapReferenceEmit)(void *ctx, GapNativeRange range, bool definition);

GapNativeRange gap_lsp_range(const GapCursor *cursor, uint32_t begin, uint32_t end);
void gap_lsp_definition(const GapNativeParse *parse, const GapBindings *bindings, uint32_t offset,
                        GapRangeEmit emit, void *ctx);
void gap_lsp_references(const GapNativeParse *parse, const GapBindings *bindings, uint32_t offset,
                        GapReferenceEmit emit, void *ctx);
GapNativeRenameTarget gap_lsp_prepare_rename(const GapNativeParse *parse, const GapBindings *bindings, uint32_t offset);
bool gap_lsp_rename(const GapNativeParse *parse, const GapBindings *bindings, uint32_t offset, StrView name,
                    GapRangeEmit emit, void *ctx, Str *error);

#ifdef __cplusplus
}
#endif
#endif
