#ifndef MEP_NIM_PARSE_H
#define MEP_NIM_PARSE_H

// Nim 2.2 source lexer. Token ordering follows compiler/lexer.nim and
// wordrecg.nim. Lines are one-based and columns are zero-based byte offsets.
#include "base/array.h"
#include "nim_ident.h"
#include "nim_literal.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum NimTokenKind {
    NIM_TOK_INVALID, NIM_TOK_EOF, NIM_TOK_SYMBOL,
    NIM_TOK_ADDR, NIM_TOK_AND, NIM_TOK_AS, NIM_TOK_ASM, NIM_TOK_BIND, NIM_TOK_BLOCK, NIM_TOK_BREAK, NIM_TOK_CASE, NIM_TOK_CAST, NIM_TOK_CONCEPT, NIM_TOK_CONST, NIM_TOK_CONTINUE, NIM_TOK_CONVERTER, NIM_TOK_DEFER, NIM_TOK_DISCARD,
    NIM_TOK_DISTINCT, NIM_TOK_DIV, NIM_TOK_DO, NIM_TOK_ELIF, NIM_TOK_ELSE, NIM_TOK_END, NIM_TOK_ENUM, NIM_TOK_EXCEPT, NIM_TOK_EXPORT, NIM_TOK_FINALLY, NIM_TOK_FOR, NIM_TOK_FROM, NIM_TOK_FUNC, NIM_TOK_IF, NIM_TOK_IMPORT, NIM_TOK_IN, NIM_TOK_INCLUDE,
    NIM_TOK_INTERFACE, NIM_TOK_IS, NIM_TOK_ISNOT, NIM_TOK_ITERATOR, NIM_TOK_LET, NIM_TOK_MACRO, NIM_TOK_METHOD, NIM_TOK_MIXIN, NIM_TOK_MOD, NIM_TOK_NIL, NIM_TOK_NOT, NIM_TOK_NOTIN, NIM_TOK_OBJECT, NIM_TOK_OF, NIM_TOK_OR, NIM_TOK_OUT, NIM_TOK_PROC,
    NIM_TOK_PTR, NIM_TOK_RAISE, NIM_TOK_REF, NIM_TOK_RETURN, NIM_TOK_SHL, NIM_TOK_SHR, NIM_TOK_STATIC, NIM_TOK_TEMPLATE, NIM_TOK_TRY, NIM_TOK_TUPLE, NIM_TOK_TYPE, NIM_TOK_USING, NIM_TOK_VAR, NIM_TOK_WHEN, NIM_TOK_WHILE, NIM_TOK_XOR, NIM_TOK_YIELD,
    NIM_TOK_INT_LIT, NIM_TOK_INT8_LIT, NIM_TOK_INT16_LIT, NIM_TOK_INT32_LIT, NIM_TOK_INT64_LIT, NIM_TOK_U_INT_LIT, NIM_TOK_U_INT8_LIT, NIM_TOK_U_INT16_LIT, NIM_TOK_U_INT32_LIT, NIM_TOK_U_INT64_LIT, NIM_TOK_FLOAT_LIT,
    NIM_TOK_FLOAT32_LIT, NIM_TOK_FLOAT64_LIT, NIM_TOK_FLOAT128_LIT, NIM_TOK_STR_LIT, NIM_TOK_R_STR_LIT, NIM_TOK_TRIPLE_STR_LIT, NIM_TOK_G_STR_LIT, NIM_TOK_G_TRIPLE_STR_LIT, NIM_TOK_CHAR_LIT, NIM_TOK_CUSTOM_LIT,
    NIM_TOK_PAR_LE, NIM_TOK_PAR_RI, NIM_TOK_BRACKET_LE, NIM_TOK_BRACKET_RI, NIM_TOK_CURLY_LE, NIM_TOK_CURLY_RI, NIM_TOK_BRACKET_DOT_LE, NIM_TOK_BRACKET_DOT_RI, NIM_TOK_CURLY_DOT_LE, NIM_TOK_CURLY_DOT_RI,
    NIM_TOK_PAR_DOT_LE, NIM_TOK_PAR_DOT_RI, NIM_TOK_COMMA, NIM_TOK_SEMI_COLON, NIM_TOK_COLON, NIM_TOK_COLON_COLON, NIM_TOK_EQUALS, NIM_TOK_DOT, NIM_TOK_DOT_DOT, NIM_TOK_BRACKET_LE_COLON, NIM_TOK_OPR, NIM_TOK_COMMENT,
    NIM_TOK_ACCENT,
} NimTokenKind;

enum { NIM_LEADING = 1, NIM_TRAILING = 2, NIM_SPACING_EOF = 4 };

typedef struct NimToken {
    NimTokenKind type;
    int base;       // 0 decimal, 1 binary, 2 octal, 3 hexadecimal
    uint8_t spacing;
    int indent;     // -1 when the token does not start a line
    StrView ident;  // interned spelling, borrowed from the lexer
    bool has_ident;
    int64_t i_number;
    double f_number;
    Str literal;
    int line, col;
    int offset_a, offset_b, comment_offset_a, comment_offset_b;  // inclusive end offsets
    int start, end;  // half-open source byte range
} NimToken;

typedef struct NimCommentSpan {
    int start, end;
} NimCommentSpan;

typedef struct NimLexer {
    NimLexCursor cursor;
    NimIdentCache cache;
    ARRAY(NimCommentSpan) plain_comments;
    NimLiteralDiagnostic diagnostic;
    void *context;
    int indent_ahead, curr_line_indent;
    bool nimpretty;
} NimLexer;

// Source borrows for the lifetime of the lexer. Use a zero-initialized token
// for the first read. Later reads replace its literal and identifier.
void nim_lexer_init(NimLexer *lexer, StrView source, bool nimpretty, NimLiteralDiagnostic diagnostic, void *context);
void nim_lexer_free(NimLexer *lexer);
void nim_lexer_next(NimLexer *lexer, NimToken *token);
void nim_token_free(NimToken *token);
bool nim_token_is_keyword(NimTokenKind kind);
const char *nim_token_name(NimTokenKind kind);
int nim_token_precedence(const NimToken *token);
int nim_unicode_operator_length(StrView source, bool *multiply);
int nim_indent_width(StrView source);
Str nim_token_string(const NimToken *token);
Str nim_pretty_token(const NimToken *token);

typedef struct NimLexDiagnostic {
    int line, col;
    StrView message;
    bool warning;
} NimLexDiagnostic;

typedef struct NimTokens {
    Arena text;
    ARRAY(NimToken) tokens;
    ARRAY(NimLexDiagnostic) errors;
} NimTokens;

// Tokenizes in nimpretty mode and collects errors, omitting warnings.
NimTokens nim_tokenize(StrView source);
void nim_tokens_free(NimTokens *result);

// Node kinds and data for a future parser. This checkout provides the lexer.
typedef enum NimNodeKind {
    NIM_NODE_EMPTY, NIM_NODE_IDENT, NIM_NODE_CHAR_LIT, NIM_NODE_INT_LIT, NIM_NODE_INT8_LIT, NIM_NODE_INT16_LIT, NIM_NODE_INT32_LIT, NIM_NODE_INT64_LIT, NIM_NODE_U_INT_LIT, NIM_NODE_U_INT8_LIT, NIM_NODE_U_INT16_LIT,
    NIM_NODE_U_INT32_LIT, NIM_NODE_U_INT64_LIT, NIM_NODE_FLOAT_LIT, NIM_NODE_FLOAT32_LIT, NIM_NODE_FLOAT64_LIT, NIM_NODE_FLOAT128_LIT, NIM_NODE_STR_LIT, NIM_NODE_R_STR_LIT, NIM_NODE_TRIPLE_STR_LIT, NIM_NODE_NIL_LIT,
    NIM_NODE_CALL, NIM_NODE_COMMAND, NIM_NODE_CALL_STR_LIT, NIM_NODE_INFIX, NIM_NODE_PREFIX, NIM_NODE_POSTFIX, NIM_NODE_EXPR_EQ_EXPR, NIM_NODE_EXPR_COLON_EXPR, NIM_NODE_IDENT_DEFS, NIM_NODE_VAR_TUPLE, NIM_NODE_PAR,
    NIM_NODE_OBJ_CONSTR, NIM_NODE_CURLY, NIM_NODE_CURLY_EXPR, NIM_NODE_BRACKET, NIM_NODE_BRACKET_EXPR, NIM_NODE_PRAGMA_EXPR, NIM_NODE_DOT_EXPR, NIM_NODE_IF_EXPR, NIM_NODE_ELIF_EXPR, NIM_NODE_ELSE_EXPR, NIM_NODE_LAMBDA,
    NIM_NODE_DO, NIM_NODE_TABLE_CONSTR, NIM_NODE_TUPLE_CONSTR, NIM_NODE_CAST, NIM_NODE_ACC_QUOTED, NIM_NODE_ASGN, NIM_NODE_GENERIC_PARAMS, NIM_NODE_FORMAL_PARAMS, NIM_NODE_OF_INHERIT, NIM_NODE_PROC_DEF,
    NIM_NODE_METHOD_DEF, NIM_NODE_CONVERTER_DEF, NIM_NODE_MACRO_DEF, NIM_NODE_TEMPLATE_DEF, NIM_NODE_ITERATOR_DEF, NIM_NODE_FUNC_DEF, NIM_NODE_OF_BRANCH, NIM_NODE_ELIF_BRANCH, NIM_NODE_EXCEPT_BRANCH,
    NIM_NODE_ELSE, NIM_NODE_ASM_STMT, NIM_NODE_PRAGMA, NIM_NODE_PRAGMA_BLOCK, NIM_NODE_IF_STMT, NIM_NODE_WHEN_STMT, NIM_NODE_FOR_STMT, NIM_NODE_WHILE_STMT, NIM_NODE_CASE_STMT, NIM_NODE_TYPE_SECTION, NIM_NODE_VAR_SECTION,
    NIM_NODE_LET_SECTION, NIM_NODE_CONST_SECTION, NIM_NODE_CONST_DEF, NIM_NODE_TYPE_DEF, NIM_NODE_YIELD_STMT, NIM_NODE_DEFER, NIM_NODE_TRY_STMT, NIM_NODE_FINALLY, NIM_NODE_RAISE_STMT, NIM_NODE_RETURN_STMT,
    NIM_NODE_BREAK_STMT, NIM_NODE_CONTINUE_STMT, NIM_NODE_BLOCK_STMT, NIM_NODE_STATIC_STMT, NIM_NODE_DISCARD_STMT, NIM_NODE_STMT_LIST, NIM_NODE_IMPORT_STMT, NIM_NODE_IMPORT_EXCEPT_STMT,
    NIM_NODE_EXPORT_STMT, NIM_NODE_EXPORT_EXCEPT_STMT, NIM_NODE_FROM_STMT, NIM_NODE_INCLUDE_STMT, NIM_NODE_BIND_STMT, NIM_NODE_MIXIN_STMT, NIM_NODE_USING_STMT, NIM_NODE_COMMENT_STMT,
    NIM_NODE_STMT_LIST_EXPR, NIM_NODE_REC_LIST, NIM_NODE_REC_CASE, NIM_NODE_REC_WHEN, NIM_NODE_TYPE_OF_EXPR, NIM_NODE_OBJECT_TY, NIM_NODE_TUPLE_TY, NIM_NODE_TUPLE_CLASS_TY, NIM_NODE_TYPE_CLASS_TY, NIM_NODE_STATIC_TY,
    NIM_NODE_REF_TY, NIM_NODE_PTR_TY, NIM_NODE_VAR_TY, NIM_NODE_OUT_TY, NIM_NODE_DISTINCT_TY, NIM_NODE_PROC_TY, NIM_NODE_ITERATOR_TY, NIM_NODE_ENUM_TY, NIM_NODE_ENUM_FIELD_DEF, NIM_NODE_ARG_LIST, NIM_NODE_WITH, NIM_NODE_WITHOUT,
    NIM_NODE_BIND,
} NimNodeKind;

typedef struct NimNode {
    NimNodeKind kind;
    int line, col, start, end;
    StrView ident, str_val, comment;
    int64_t int_val;
    double float_val;
    int base;
    bool block_arg;
    ARRAY(struct NimNode *) kids;
} NimNode;

#ifdef __cplusplus
}
#endif
#endif
