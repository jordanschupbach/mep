#ifndef MEP_PYTHON_LSP_SYMBOLS_H
#define MEP_PYTHON_LSP_SYMBOLS_H

#include "python_lsp_source.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    StrView name;
    Str detail;
    int kind, line_start, line_end, sel_col_start, sel_col_end, sel_line, parent;
} PythonSymbol;

typedef ARRAY(PythonSymbol) PythonSymbols;

// Symbol names borrow the syntax tree. Detail strings belong to the result.
PythonSymbols python_lsp_symbols(PythonLspSource source, const PyNode *module);
void python_lsp_symbols_free(PythonSymbols *symbols);

#ifdef __cplusplus
}
#endif
#endif
