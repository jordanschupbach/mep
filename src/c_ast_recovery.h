#ifndef MEP_C_AST_RECOVERY_H
#define MEP_C_AST_RECOVERY_H

#include "c_ast_lex.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef void (*CAstPeekToken)(void *context, size_t ahead, CAstLexToken *token);

void c_ast_sync_statement(size_t *cursor, CAstPeekToken peek, void *context);
void c_ast_skip_balanced(size_t *cursor, CAstPeekToken peek, void *context);
unsigned c_ast_skip_attributes(size_t *cursor, CAstPeekToken peek, void *context);

#ifdef __cplusplus
}
#endif
#endif
