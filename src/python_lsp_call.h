#ifndef MEP_PYTHON_LSP_CALL_H
#define MEP_PYTHON_LSP_CALL_H

#include "python_lexer.h"

typedef struct {
    Str callee;
    StrView keyword;
    int active_param;
} PythonCallSite;

// The result owns the callee and borrows the keyword from the token stream.
PythonCallSite python_lsp_call_site(const PythonToken *tokens, size_t count, PythonPosition pos);

#endif
