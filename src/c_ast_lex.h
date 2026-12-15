#ifndef MEP_C_AST_LEX_H
#define MEP_C_AST_LEX_H

#include "c_ast_source.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum CAstTokenKind {
    C_AST_END, C_AST_IDENT, C_AST_KEYWORD, C_AST_NUMBER, C_AST_CHAR, C_AST_STRING, C_AST_PUNCT, C_AST_HASH,
} CAstTokenKind;

typedef struct CAstLexSpan {
    CPos start, end;
} CAstLexSpan;

typedef struct CAstLexToken {
    CAstTokenKind kind;
    StrView text;
    CAstLexSpan span;
    int directive;
    bool unterminated;
} CAstLexToken;

// Views are borrowed for each callback. The directive callback returns the
// index to attach to tokens on that directive, including its opening hash.
typedef struct CAstLexCallbacks {
    void *context;
    void (*token)(void *context, CAstLexToken token);
    void (*comment)(void *context, CAstLexSpan span, StrView text, bool block, bool own_line);
    void (*error)(void *context, CAstLexSpan span, const char *code, StrView message);
    int (*directive)(void *context, CAstLexSpan span, StrView text);
} CAstLexCallbacks;

bool c_ast_keyword(StrView name);
bool c_ast_type_keyword(StrView name);
bool c_ast_qualifier(StrView name);
size_t c_ast_punctuator_length(StrView source);
bool c_ast_ident_start(unsigned char c);
bool c_ast_ident_char(unsigned char c);
void c_ast_lex(const CAstSource *source, const CAstLexCallbacks *callbacks);

#ifdef __cplusplus
}
#endif
#endif
