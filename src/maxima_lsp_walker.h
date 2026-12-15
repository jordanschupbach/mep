#ifndef MEP_MAXIMA_LSP_WALKER_H
#define MEP_MAXIMA_LSP_WALKER_H

#include "maxima_lsp_index.h"
#include "maxima_parser.h"

#ifdef __cplusplus
extern "C" {
#endif

// Builds an index for one document. The destination must be initialized and empty.
void mx_lsp_walk(const MxDocument *parse, MxLspIndex *index);
// Initializes a fresh index from source lines and releases the intermediate AST.
void mx_lsp_build_index(MxLspIndex *index, const StrView *lines, size_t count);

#ifdef __cplusplus
}
#endif
#endif
