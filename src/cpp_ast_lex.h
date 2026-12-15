#ifndef MEP_CPP_AST_LEX_H
#define MEP_CPP_AST_LEX_H

#include "base/array.h"
#include "base/str.h"
#include "cpp_ast_fields.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef CppPos CppLexPos;

typedef enum CppLexKind {
    CPP_LEX_END, CPP_LEX_IDENT, CPP_LEX_KEYWORD, CPP_LEX_NUMBER, CPP_LEX_STRING, CPP_LEX_CHAR, CPP_LEX_OP,
} CppLexKind;

typedef struct CppLexToken {
    CppLexKind kind;
    StrView text;
    CppLexPos start, end;
    bool bol, space_before, unterminated;
    int directive_line;
} CppLexToken;

typedef struct CppLexComment {
    CppLexPos start, end;
    StrView text;
    bool own_line, block, doc;
} CppLexComment;

typedef struct CppLexError {
    CppLexPos start, end;
    const char *code;
    Str message;
} CppLexError;

typedef struct CppLexResult {
    Str source;
    ARRAY(CppLexToken) tokens;
    ARRAY(CppLexComment) comments;
    ARRAY(CppLexError) errors;
} CppLexResult;

/** @brief Tokenizes source after line splicing; token and comment views live until result is freed. */
CppLexResult cpp_lex(const StrView *lines, size_t count, bool collect_errors, bool collect_comments);
void cpp_lex_free(CppLexResult *result);
bool cpp_lex_pos_less(CppLexPos a, CppLexPos b);
bool cpp_lex_ident_start(unsigned char c);
bool cpp_lex_ident_char(unsigned char c);
bool cpp_lex_keyword(StrView word);
bool cpp_lex_fundamental_type(StrView word);

#ifdef __cplusplus
}
#endif
#endif
