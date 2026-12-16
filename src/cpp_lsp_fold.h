#ifndef MEP_CPP_LSP_FOLD_H
#define MEP_CPP_LSP_FOLD_H

#include "cpp_ast_lex.h"

typedef struct CppFoldRange {
    int start_line, end_line;
    const char *kind;
} CppFoldRange;

typedef ARRAY(CppFoldRange) CppFoldRanges;

void cpp_lsp_folds(const StrView *lines, size_t count, CppFoldRanges *out);
void cpp_lsp_folds_free(CppFoldRanges *folds);

#endif
