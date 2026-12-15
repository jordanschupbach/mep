#ifndef MEP_LISP_LSP_LOCAL_H
#define MEP_LISP_LSP_LOCAL_H

#include "lisp_lsp_scope.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum LispLocalFunctionKind {
    LISP_LOCAL_FLET, LISP_LOCAL_LABELS, LISP_LOCAL_MACROLET,
} LispLocalFunctionKind;

typedef enum LispLambdaBindingKind {
    LISP_LAMBDA_ORDINARY, LISP_LAMBDA_MACRO, LISP_LAMBDA_METHOD, LISP_LAMBDA_GENERIC,
} LispLambdaBindingKind;

typedef enum LispLocalDeclaration {
    LISP_LOCAL_IGNORE, LISP_LOCAL_IGNORABLE, LISP_LOCAL_SPECIAL,
} LispLocalDeclaration;

typedef struct LispLocalWalk {
    const LispReaderTree *tree;
    LispScopeIndex *index;
    void *context;
    void (*walk)(void *context, int node, int scope, bool suppress_checks);
    void (*bind_lexical)(void *context, int node, int scope, const char *origin);
    void (*bind_tag)(void *context, int node, int scope);
    void (*bind_loop_variable)(void *context, int node, int scope);
    void (*bind_block)(void *context, int node, int scope, StrView origin);
    void (*bind_function)(void *context, int definition, int name, int scope, LispLocalFunctionKind kind);
    void (*walk_function)(void *context, int definition, int name, int scope, LispLocalFunctionKind kind);
    void (*diagnose)(void *context, LispReaderRange range, bool informational, const char *code, StrView message);
    void (*walk_data)(void *context, int node);
    void (*bind_parameter)(void *context, int node, int scope, StrView origin, bool check_unused, bool suppress);
    int (*lookup_local)(void *context, StrView name, LispScopeNamespace ns, int scope);
    void (*declare)(void *context, int binding, LispLocalDeclaration declaration);
} LispLocalWalk;

void lisp_lsp_walk_loop(const LispLocalWalk *walker, int form, int outer);
void lisp_lsp_walk_let(const LispLocalWalk *walker, int form, int scope, bool sequential, bool prog);
void lisp_lsp_walk_local_functions(const LispLocalWalk *walker, int form, int scope, LispLocalFunctionKind kind);
void lisp_lsp_walk_do(const LispLocalWalk *walker, int form, int scope, bool sequential);
void lisp_lsp_walk_body(const LispLocalWalk *walker, int form, size_t from, int scope, bool allow_doc,
                        bool tagbody, bool allow_declare);
int lisp_lsp_walk_lambda(const LispLocalWalk *walker, int form, size_t lambda_index, size_t body_index, int outer,
                         StrView origin, LispLambdaBindingKind kind, int block, bool conditional);
void lisp_lsp_walk_method(const LispLocalWalk *walker, int form, size_t first, int outer, int name, bool conditional);
void lisp_lsp_bind_lambda_list(const LispLocalWalk *walker, int list, int scope, LispLambdaBindingKind kind,
                              StrView origin, bool conditional);
void lisp_lsp_walk_tagbody(const LispLocalWalk *walker, int form, size_t from, int scope);

#ifdef __cplusplus
}
#endif
#endif
