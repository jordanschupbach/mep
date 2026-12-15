#ifndef MEP_VB_FORMAT_LEX_H
#define MEP_VB_FORMAT_LEX_H

#include "base/array.h"
#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum VbLexKind {
    VB_LEX_IDENTIFIER, VB_LEX_KEYWORD, VB_LEX_NUMBER, VB_LEX_STRING, VB_LEX_OPERATOR,
    VB_LEX_COMMENT, VB_LEX_CONTINUATION, VB_LEX_DIRECTIVE, VB_LEX_NEWLINE,
} VbLexKind;

typedef struct VbLexToken {
    VbLexKind kind;
    StrView text;
    int line, col, end_line;
    const char *canon;
} VbLexToken;

typedef ARRAY(VbLexToken) VbLexTokens;

/* Appends tokens borrowing source bytes. Release the array with array_free. */
void vb_lex(StrView source, VbLexTokens *out);
bool vb_lex_iequals(StrView a, StrView b);
const char *vb_lex_reserved(StrView word);
const char *vb_lex_keyword(StrView word);

#ifdef __cplusplus
}
#endif

#endif
