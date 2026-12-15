#ifndef MEP_PYTHON_FORMAT_VERIFY_H
#define MEP_PYTHON_FORMAT_VERIFY_H

#include "python_format_lexer.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    PythonFormatTokenKind kind;
    Str text;
    bool stmt_start;
} PythonFormatProofToken;

typedef ARRAY(PythonFormatProofToken) PythonFormatProof;

void python_format_proof_append(PythonFormatProof *proof, const PythonFormatToken *tokens, size_t count);
void python_format_proof_free(PythonFormatProof *proof);
bool python_format_verify(const PythonFormatProof *before, const PythonFormatProof *after, Str *why);

#ifdef __cplusplus
}
#endif
#endif
