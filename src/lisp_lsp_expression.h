#ifndef MEP_LISP_LSP_EXPRESSION_H
#define MEP_LISP_LSP_EXPRESSION_H

#include "lisp_lsp_local.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct LispExpressionWalk {
    const LispLocalWalk *local;
    const IntMap *definition_forms;
    const StrMap *own_packages;
    LispBindingNameAt binding_at;
    int *checks_off, *conditional, *macro_body;
    bool *dynamic_definitions;
    void (*walk_form)(void *context, int form, int scope);
    void (*hint)(void *context, LispReaderRange range, const char *code, StrView message);
} LispExpressionWalk;

int lisp_lsp_use(const LispExpressionWalk *walker, int node, LispScopeNamespace ns, int scope, bool write, bool call);
void lisp_lsp_note_unknown_operator(const LispExpressionWalk *walker, int occurrence);
void lisp_lsp_write_variable(const LispExpressionWalk *walker, int node, int scope, bool read);
void lisp_lsp_walk_place(const LispExpressionWalk *walker, int node, int scope, bool read);
void lisp_lsp_def_occurrence(const LispExpressionWalk *walker, int form, int name);
void lisp_lsp_walk_expression(const LispExpressionWalk *walker, int node, int scope);
void lisp_lsp_walk_data(const LispExpressionWalk *walker, int node);
void lisp_lsp_walk_function_ref(const LispExpressionWalk *walker, int node, int scope);
void lisp_lsp_walk_functionish(const LispExpressionWalk *walker, int node, int scope);
void lisp_lsp_sweep_macro_args(const LispExpressionWalk *walker, int form, size_t from, int scope);
bool lisp_lsp_walk_feature_clause(const LispExpressionWalk *walker, int clause, int scope);
void lisp_lsp_walk_class(const LispExpressionWalk *walker, int form, int scope);
void lisp_lsp_walk_struct(const LispExpressionWalk *walker, int form, int scope);

#ifdef __cplusplus
}
#endif
#endif
