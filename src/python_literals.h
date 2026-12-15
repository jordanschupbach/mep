#ifndef MEP_PYTHON_LITERALS_H
#define MEP_PYTHON_LITERALS_H

#include "python_lexer.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    StrView expression;
    PythonPosition start;
} PythonInterpolation;

typedef ARRAY(PythonInterpolation) PythonInterpolations;

// Decode the display escapes used in docstrings and hover.
Str python_decode_string(StrView text, StrView prefix, bool unterminated);

// The result owns its array. Its expression views borrow the token text.
PythonInterpolations python_string_interpolations(StrView text, PythonPosition start, bool unterminated);
void python_interpolations_free(PythonInterpolations *parts);

#ifdef __cplusplus
}
#endif
#endif
