#ifndef MEP_PYTHON_LSP_VOCAB_H
#define MEP_PYTHON_LSP_VOCAB_H

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

// A completion label, its detail or signature, and its hover documentation.
typedef struct {
    const char *name, *detail, *doc;
} PythonLspVocabEntry;

typedef struct {
    const PythonLspVocabEntry *items;
    size_t len;
} PythonLspVocab;

PythonLspVocab python_lsp_keyword_vocab(void);
PythonLspVocab python_lsp_builtin_vocab(void);
PythonLspVocab python_lsp_exception_vocab(void);
PythonLspVocab python_lsp_dunder_vocab(void);
PythonLspVocab python_lsp_module_vocab(void);
PythonLspVocab python_lsp_module_members(StrView module);
PythonLspVocab python_lsp_type_members(StrView type);
bool python_lsp_is_builtin(StrView name);

#ifdef __cplusplus
}
#endif

#endif
