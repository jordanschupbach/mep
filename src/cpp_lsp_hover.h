#ifndef MEP_CPP_LSP_HOVER_H
#define MEP_CPP_LSP_HOVER_H

#include "cpp_lsp_lookup.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct CppIndexHover {
    bool found;
    Str text;
    int line, col_start, col_end;
} CppIndexHover;

// The caller owns the returned text.
CppIndexHover cpp_index_hover_at(const CppIndexData *index, const StrView *lines, size_t count,
                                 int line, int col, Str (*file_name)(StrView path));
bool cpp_index_callable(CppSymbolKind kind);
CppLspArity cpp_index_read_symbol_arity(const void *context, int id);
void cpp_index_collect_overloads(const CppIndexData *index, int id, CppLspOverloadIds *out);

#ifdef __cplusplus
}
#endif

#endif
