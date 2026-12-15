#ifndef MEP_C_AST_PARSE_SPECIFIERS_H
#define MEP_C_AST_PARSE_SPECIFIERS_H

#include "c_ast_parse_expression.h"
#include "c_ast_typedefs.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct CAstDeclSpec {
    CType type;
    CNode *tag;
    unsigned flags;
    bool empty, saw_type;
    CPos start, end;
} CAstDeclSpec;

bool c_ast_macro_type_ends_at(const CAstParserCursor *cursor, size_t ahead);
void c_ast_parse_specifiers(CAstExpressionParser *parser, CAstDeclSpec *out);
bool c_ast_looks_like_declaration(const CAstParserCursor *cursor, const CAstTypedefs *typedefs);
bool c_ast_looks_like_type(CAstExpressionParser *parser);
CNode *c_ast_parse_type_name(CAstExpressionParser *parser);

#ifdef __cplusplus
}
#endif
#endif
