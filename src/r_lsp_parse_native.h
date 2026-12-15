#ifndef MEP_R_LSP_PARSE_NATIVE_H
#define MEP_R_LSP_PARSE_NATIVE_H

#include "r_lsp_lex.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    R_AST_ERROR,
    R_AST_NUM,
    R_AST_STR,
    R_AST_BOOL,
    R_AST_NULL,
    R_AST_NA,
    R_AST_INF,
    R_AST_NAN,
    R_AST_IDENT,
    R_AST_DOTS,
    R_AST_MISSING,
    R_AST_CALL,
    R_AST_INDEX,
    R_AST_FUNCTION,
    R_AST_IF,
    R_AST_FOR,
    R_AST_WHILE,
    R_AST_REPEAT,
    R_AST_BREAK,
    R_AST_NEXT,
    R_AST_BLOCK,
    R_AST_PAREN,
    R_AST_BINARY,
    R_AST_UNARY,
} RAstKind;

typedef ARRAY(int) RAstIndices;

typedef struct {
    Str name;
    RLexRange name_range;
    int value;
} RAstArg;

typedef ARRAY(RAstArg) RAstArgs;

typedef struct {
    RAstKind kind;
    RLexRange range;
    Str text;
    RAstIndices kids;
    RAstArgs args;
} RAstNode;

typedef struct {
    RLexRange range;
    const char *code;
    Str message;
} RAstError;

typedef struct {
    ARRAY(RAstNode) nodes;
    RAstIndices roots;
    RLexComments comments;
    ARRAY(RAstError) errors;
} RAst;

RAst r_lsp_parse(const StrView *lines, size_t count);
void r_lsp_parse_free(RAst *result);

#ifdef __cplusplus
}
#endif
#endif
