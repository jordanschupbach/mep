#ifndef MEP_CPP_LSP_SYMBOLS_H
#define MEP_CPP_LSP_SYMBOLS_H

#include "base/array.h"
#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct CppOutlineSymbol {
    Str name, detail;
    int kind, line_start, line_end;
    int sel_line, sel_col_start, sel_col_end;
    int parent;
} CppOutlineSymbol;

typedef ARRAY(CppOutlineSymbol) CppOutlineSymbols;

// Siblings are ordered by source line, with each subtree emitted together.
// The parent field indexes this result, or is -1 for top-level entries.
void cpp_lsp_collect_symbols(const StrView *lines, size_t count, CppOutlineSymbols *out);
void cpp_lsp_outline_free(CppOutlineSymbols *symbols);

#ifdef __cplusplus
}
#endif
#endif
