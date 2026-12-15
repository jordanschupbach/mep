#ifndef MEP_C_AST_PARSE_DECLARATION_H
#define MEP_C_AST_PARSE_DECLARATION_H

#include "c_ast_parse_expression.h"

#ifdef __cplusplus
extern "C" {
#endif

CNode *c_ast_parse_declaration(CAstExpressionParser *parser, bool file_scope);
bool c_ast_starts_declaration(const CAstParserCursor *cursor);

#ifdef __cplusplus
}
#endif
#endif
