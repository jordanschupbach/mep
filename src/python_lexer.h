#ifndef MEP_PYTHON_LEXER_H
#define MEP_PYTHON_LEXER_H

#include "base/array.h"
#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct { int line, col; } PythonPosition;

typedef enum {
    PY_TOKEN_END, PY_TOKEN_NEWLINE, PY_TOKEN_INDENT, PY_TOKEN_DEDENT,
    PY_TOKEN_NAME, PY_TOKEN_KEYWORD, PY_TOKEN_NUMBER, PY_TOKEN_STRING, PY_TOKEN_OP,
} PythonTokenKind;

typedef struct {
    PythonTokenKind kind;
    Str text, str_prefix;
    PythonPosition start, end;
    bool unterminated;
} PythonToken;

typedef struct {
    PythonPosition start, end;
    const char *code;
    Str message;
} PythonLexError;

typedef struct {
    int line, col;
    Str text;
    bool own_line;
} PythonComment;

typedef ARRAY(PythonToken) PythonTokens;
typedef ARRAY(PythonLexError) PythonLexErrors;
typedef ARRAY(PythonComment) PythonComments;
typedef ARRAY(int) PythonLineDepths;

typedef struct {
    PythonTokens tokens;
    PythonLexErrors errors;
    PythonComments comments;
    PythonLineDepths depth;
} PythonLexResult;

// Source lines exclude their trailing newlines. The token stream ends with
// an End token, and the result owns all of its arrays and text.
PythonLexResult python_tokenize(const StrView *lines, size_t count, bool recover_brackets,
                                bool collect_comments, bool collect_depth);
void python_lex_result_free(PythonLexResult *result);
bool python_is_keyword(StrView name);
bool python_is_ident_start(unsigned char c);
bool python_is_ident_char(unsigned char c);

#ifdef __cplusplus
}
#endif
#endif
