#ifndef MEP_PYTHON_LSP_SEMANTIC_H
#define MEP_PYTHON_LSP_SEMANTIC_H

#include "python_lsp_bindings.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    PY_SEM_NAMESPACE, PY_SEM_TYPE, PY_SEM_CLASS, PY_SEM_PARAMETER,
    PY_SEM_VARIABLE, PY_SEM_FUNCTION, PY_SEM_METHOD,
} PythonSemanticType;

enum { PY_SEM_DECLARATION = 1u << 0, PY_SEM_IMPLICIT = 1u << 1 };

typedef struct {
    int line, col_start, col_end;
    PythonSemanticType type;
    unsigned modifiers;
} PythonSemanticToken;

typedef ARRAY(PythonSemanticToken) PythonSemanticTokens;
typedef ARRAY(int) PythonSemanticData;

PythonSemanticTokens python_semantic_tokens(const StrView *lines, size_t count);
void python_semantic_tokens_free(PythonSemanticTokens *tokens);
PythonSemanticData python_semantic_encode(const PythonSemanticTokens *tokens);
void python_semantic_data_free(PythonSemanticData *data);

#ifdef __cplusplus
}
#endif
#endif
