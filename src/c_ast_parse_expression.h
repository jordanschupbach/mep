#ifndef MEP_C_AST_PARSE_EXPRESSION_H
#define MEP_C_AST_PARSE_EXPRESSION_H

#include "c_ast_recovery.h"
#include "c_ast_cursor.h"
#include "c_ast_diagnostics.h"
#include "c_ast_parse_unit.h"
#include "c_ast_typedefs.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct CAstExpressionParser {
    CAstParserCursor *cursor;
    int *depth;
    int max_depth;
    CAstParserDiagnostics *diagnostics;
    CAstTypedefs *typedefs;
} CAstExpressionParser;

CNode *c_ast_parser_make(CNodeKind kind, const CPos *start);
bool c_ast_parser_expect(CAstExpressionParser *parser, const char *punctuator, const char *description);
CNode *c_ast_parse_initializer(CAstExpressionParser *parser);
CNode *c_ast_parse_static_assert(CAstExpressionParser *parser);
CNode *c_ast_parse_asm(CAstExpressionParser *parser);
CNode *c_ast_parse_compound(CAstExpressionParser *parser);
CNode *c_ast_parse_expression(CAstExpressionParser *parser);
CNode *c_ast_parse_assignment(CAstExpressionParser *parser);
CNode *c_ast_parse_conditional(CAstExpressionParser *parser);

#ifdef __cplusplus
}
#endif
#endif
