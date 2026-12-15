#ifndef MEP_C_AST_EXPRESSION_H
#define MEP_C_AST_EXPRESSION_H

#include "c_ast_lex.h"

#ifdef __cplusplus
extern "C" {
#endif

int c_ast_binary_precedence(StrView operator_text);
bool c_ast_assignment_operator(StrView operator_text);
bool c_ast_prefix_operator(StrView operator_text);
bool c_ast_starts_unary_operand(CAstTokenKind kind, StrView text);

// Appends the decoded bytes of one string literal, including embedded NULs.
void c_ast_decode_string(Str *out, StrView raw);

#ifdef __cplusplus
}
#endif
#endif
