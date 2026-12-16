#ifndef MEP_PYTHON_LSP_FOLDS_H
#define MEP_PYTHON_LSP_FOLDS_H

#include "python_ast_native.h"

typedef struct {
    int start_line, end_line;
    const char *kind;
} PythonFold;

typedef ARRAY(PythonFold) PythonFolds;

PythonFolds python_lsp_folds(const PythonParseResult *parse);
void python_lsp_folds_free(PythonFolds *folds);

#endif
