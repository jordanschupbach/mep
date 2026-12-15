#ifndef MEP_MAXIMA_LSP_NAVIGATION_H
#define MEP_MAXIMA_LSP_NAVIGATION_H

#include "maxima_lsp_index.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct MxLspLocation {
    MxLexRange range;
    Str path;
    bool found;
} MxLspLocation;

typedef struct MxLspReference {
    MxLexRange range;
    bool is_write, is_definition;
} MxLspReference;

typedef ARRAY(MxLspReference) MxLspReferences;

// Resolves the name under the cursor, or a file argument when directory is set.
// Release the location's path with str_free.
MxLspLocation mx_lsp_definition(const StrView *lines, size_t count, int line, int col, StrView directory);

// Returns references in source order. Free the result with mx_lsp_references_free.
MxLspReferences mx_lsp_references(const StrView *lines, size_t count, int line, int col);
void mx_lsp_references_free(MxLspReferences *references);

#ifdef __cplusplus
}
#endif
#endif
