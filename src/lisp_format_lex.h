#ifndef MEP_LISP_FORMAT_LEX_H
#define MEP_LISP_FORMAT_LEX_H

#include "base/array.h"
#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum LispFormatTokenKind {
    LISP_FMT_OPEN, LISP_FMT_CLOSE, LISP_FMT_ATOM, LISP_FMT_STRING,
    LISP_FMT_PREFIX, LISP_FMT_COMMENT, LISP_FMT_BLOCK,
} LispFormatTokenKind;

typedef struct LispFormatToken {
    size_t start, end;
    LispFormatTokenKind kind;
} LispFormatToken;

typedef ARRAY(LispFormatToken) LispFormatTokens;

typedef struct LispFormatLexed {
    LispFormatTokens tokens;
    const char *error;  // NULL on success. Error text has static lifetime.
    int error_line;     // One-based on failure.
} LispFormatLexed;

bool lisp_format_is_whitespace(char ch);
bool lisp_format_is_digit(char ch);
size_t lisp_format_utf8_width(unsigned char ch);

LispFormatLexed lisp_format_lex(StrView source);
void lisp_format_lex_free(LispFormatLexed *lexed);
Str lisp_format_fix_gaps(StrView source, const LispFormatTokens *tokens);
bool lisp_format_same_tokens(StrView left, const LispFormatTokens *left_tokens,
                             StrView right, const LispFormatTokens *right_tokens);

#ifdef __cplusplus
}
#endif

#endif
