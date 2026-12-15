#ifndef MEP_GO_PRINT_EXPR_H
#define MEP_GO_PRINT_EXPR_H

#include "go_print_emit.h"

#ifdef __cplusplus
extern "C" {
#endif

enum { GO_PRINT_COMMA_TERM = 1, GO_PRINT_NO_INDENT = 2 };

typedef struct GoPrinter {
    GoPrintEmitter *emitter;
    bool failed;
} GoPrinter;

void go_print_expression(GoPrinter *printer, GoAstNode *node, int precedence, int depth);
void go_print_expression_list(GoPrinter *printer, GoAstPos previous, const GoAstNodeArray *list,
                              int depth, unsigned mode, GoAstPos next, bool incomplete);

typedef enum GoPrintParameterMode {
    GO_PRINT_FUNC_PARAMS, GO_PRINT_FUNC_TYPE_PARAMS, GO_PRINT_TYPE_PARAMS,
} GoPrintParameterMode;

void go_print_ident_list(GoPrinter *printer, const GoAstIdentArray *list, bool indent);
void go_print_parameters(GoPrinter *printer, GoAstFieldList *fields, GoPrintParameterMode mode);
void go_print_signature(GoPrinter *printer, GoAstFuncType *type);
void go_print_fields(GoPrinter *printer, GoAstFieldList *fields, bool structure, bool incomplete);

#ifdef __cplusplus
}
#endif
#endif
