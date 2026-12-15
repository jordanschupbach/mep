#ifndef MEP_LISP_LSP_FORM_H
#define MEP_LISP_LSP_FORM_H

#include "lisp_lsp_expression.h"
#include "lisp_lsp_call.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum LispFormBindingKind {
    LISP_FORM_LEXICAL, LISP_FORM_PARAM, LISP_FORM_SYMBOL_MACRO, LISP_FORM_ITERATOR_MACRO, LISP_FORM_LOOP_VAR,
} LispFormBindingKind;

typedef struct LispFormWalk {
    const LispExpressionWalk *expression;
    bool *custom_readtable;
    void (*bind)(void *context, int node, int scope, LispFormBindingKind kind, StrView origin, bool check_unused);
    bool (*is_macro)(void *context, int binding);
    void (*check_binding_call)(void *context, int form, int binding, StrView name, bool global);
    LispCallReport diagnose;
} LispFormWalk;

void lisp_lsp_walk_form(const LispFormWalk *walker, int form, int scope);

#ifdef __cplusplus
}
#endif
#endif
