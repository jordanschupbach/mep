#ifndef MEP_C_AST_PARSE_TAG_H
#define MEP_C_AST_PARSE_TAG_H

#include "c_ast_parse_expression.h"
#include "c_ast_typedefs.h"

#ifdef __cplusplus
extern "C" {
#endif

CNode *c_ast_parse_record(CAstExpressionParser *parser);
CNode *c_ast_parse_enum(CAstExpressionParser *parser);

#ifdef __cplusplus
}
#endif
#endif
