#ifndef MEP_OBJC_LSP_LEX_H
#define MEP_OBJC_LSP_LEX_H

#include "base/array.h"
#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum ObjcTokenKind {
    OBJC_TOKEN_IDENT,
    OBJC_TOKEN_AT_WORD,
    OBJC_TOKEN_NUMBER,
    OBJC_TOKEN_STRING,
    OBJC_TOKEN_CHAR,
    OBJC_TOKEN_PUNCT,
    OBJC_TOKEN_COMMENT,
    OBJC_TOKEN_DOC,
    OBJC_TOKEN_PREPROC,
} ObjcTokenKind;

typedef struct ObjcToken {
    ObjcTokenKind kind;
    int line, col, end_line, end_col;
    size_t off, end_off;
} ObjcToken;

typedef struct ObjcLex {
    ARRAY(ObjcToken) tokens;
    ARRAY(int) significant;  // indices into tokens
    ARRAY(int) match;        // partner by significant index, or -1
} ObjcLex;

bool objc_ident_start(unsigned char c);
bool objc_ident_char(unsigned char c);
ObjcLex objc_lex(StrView source);
void objc_lex_free(ObjcLex *lex);

#ifdef __cplusplus
}
#endif
#endif
