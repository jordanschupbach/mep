#ifndef MEP_C_AST_PARSE_UNIT_H
#define MEP_C_AST_PARSE_UNIT_H

#include "c_ast_frontend.h"
#include "c_ast_node.h"

#ifdef __cplusplus
extern "C" {
#endif

// Parses the active tokens, appends syntax errors in source order, and
// returns an owned tree. typedef_names, when supplied, receives an owned list.
CNode *c_ast_parse_unit(CAstFrontend *frontend, StrList *typedef_names);

#ifdef __cplusplus
}
#endif
#endif
