#ifndef MEP_CPP_LSP_NAVIGATION_H
#define MEP_CPP_LSP_NAVIGATION_H

#include "cpp_lsp_lookup.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct CppIndexLocation {
    bool found;
    int line, col;
    // Borrows the index. An empty path refers to the current document.
    StrView path;
} CppIndexLocation;

CppIndexLocation cpp_index_definition_at(const CppIndexData *index, const StrView *lines, size_t count,
                                         int line, int col);
CppLspRefResult cpp_index_references_at(const CppIndexData *index, StrView source_line, int line, int col,
                                       Str (*file_name)(StrView path));

#ifdef __cplusplus
}
#endif

#endif
