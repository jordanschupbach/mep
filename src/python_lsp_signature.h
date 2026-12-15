#ifndef MEP_PYTHON_LSP_SIGNATURE_H
#define MEP_PYTHON_LSP_SIGNATURE_H

#include "python_lexer.h"
#include "python_lsp_analysis.h"
#include "python_lsp_vocab.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    Str label, documentation;
    StrList params;
    int active_param;
} PythonSignature;

const PythonLspVocabEntry *python_lsp_import_vocab(const PythonBinding *binding);
PythonSignature python_lsp_signature(const PythonLspAnalysis *analysis, const PythonTokens *tokens,
                                     PythonPosition pos);
void python_lsp_signature_free(PythonSignature *signature);

#ifdef __cplusplus
}
#endif
#endif
