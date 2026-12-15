#ifndef MEP_PYTHON_LSP_HOVER_H
#define MEP_PYTHON_LSP_HOVER_H

#include "python_ast_native.h"
#include "python_lsp_analysis.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    Str text;
    int line, col_start, col_end;
} PythonHover;

PythonHover python_lsp_hover(PythonLspSource source, const PythonParseResult *parse,
                             const PythonLspAnalysis *analysis, PythonPosition pos);

#ifdef __cplusplus
}
#endif
#endif
