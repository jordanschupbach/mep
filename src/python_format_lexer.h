#ifndef MEP_PYTHON_FORMAT_LEXER_H
#define MEP_PYTHON_FORMAT_LEXER_H

#include "base/array.h"
#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    PY_FORMAT_NAME, PY_FORMAT_KEYWORD, PY_FORMAT_NUMBER, PY_FORMAT_STRING,
    PY_FORMAT_OP, PY_FORMAT_COMMENT,
} PythonFormatTokenKind;

typedef struct {
    PythonFormatTokenKind kind;
    StrView text;
    int line;
} PythonFormatToken;

typedef ARRAY(PythonFormatToken) PythonFormatTokens;

typedef struct {
    PythonFormatTokens tokens;
    int indent, blank_before, first_line, comment_col;
} PythonFormatLine;

typedef ARRAY(PythonFormatLine) PythonFormatLines;

typedef struct {
    PythonFormatLines lines;
    Str error;
    int error_line;
} PythonFormatLexResult;

// Token text borrows the source. The result owns the line and token arrays.
PythonFormatLexResult python_format_lex(StrView source);
void python_format_lex_free(PythonFormatLexResult *result);

#ifdef __cplusplus
}
#endif
#endif
