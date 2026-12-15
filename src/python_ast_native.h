#ifndef MEP_PYTHON_AST_NATIVE_H
#define MEP_PYTHON_AST_NATIVE_H

#include "python_lexer.h"
#include "python_nodes.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    PyNode *module;
    PythonLexResult lex;
} PythonParseResult;

// The result owns the tree, token stream, diagnostics, comments, and line depth.
PythonParseResult python_parse(const StrView *lines, size_t count);
void python_parse_result_free(PythonParseResult *result);

#ifdef __cplusplus
}
#endif
#endif
