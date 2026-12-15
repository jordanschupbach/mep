#ifndef MEP_C_AST_PARSE_DECLARATOR_H
#define MEP_C_AST_PARSE_DECLARATOR_H

#include "c_ast_parse_expression.h"
#include "c_ast_typedefs.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct CAstDeclarator {
    Str name;
    CPos name_pos;
    int name_end_col;
    CType type;
    CAstNodeList params;
    bool top_function, kandr;
    unsigned flags;
    CPos start, end;
} CAstDeclarator;

void c_ast_parse_declarator(CAstExpressionParser *parser, const CType *base, bool abstract_ok,
                            CAstDeclarator *out);
void c_ast_declarator_apply(CAstDeclarator *declarator, CNode *node, bool transfer_parameters);
void c_ast_declarator_clear(CAstDeclarator *declarator);

#ifdef __cplusplus
}
#endif
#endif
