#ifndef MEP_LISP_LSP_DEFINITION_INDEX_H
#define MEP_LISP_LSP_DEFINITION_INDEX_H

#include "lisp_lsp_lambda.h"
#include "lisp_lsp_scope.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum LispGlobalKind {
    LISP_GLOBAL_VARIABLE, LISP_GLOBAL_CONSTANT, LISP_GLOBAL_SYMBOL_MACRO, LISP_GLOBAL_FUNCTION,
    LISP_GLOBAL_MACRO, LISP_GLOBAL_GENERIC, LISP_GLOBAL_ACCESSOR, LISP_GLOBAL_STRUCT_FUNCTION,
    LISP_GLOBAL_SETF, LISP_GLOBAL_TYPE,
} LispGlobalKind;

typedef struct LispGlobalDefinition {
    int node, count;
    LispScopeNamespace ns;
    LispGlobalKind kind;
    LispReaderRange range, form_range;
    Str name, origin, lambda_text;
    StrView package, doc;  // Borrowed from the reader tree.
    LispLspLambdaShape shape;
    bool conditional, has_shape, check_keys;
} LispGlobalDefinition;

typedef struct LispGlobalRedefinition {
    int first, replacement;
} LispGlobalRedefinition;

typedef struct LispGlobalDefinitions {
    ARRAY(LispGlobalDefinition) bindings;
    ARRAY(LispGlobalRedefinition) redefinitions;
    IntMap forms;  // First binding associated with each defining form.
    StrMap packages;
    bool dynamic;
} LispGlobalDefinitions;

LispGlobalDefinitions lisp_lsp_collect_definitions(const LispReaderTree *tree, const StrView *lines, size_t count);
void lisp_lsp_definitions_free(LispGlobalDefinitions *definitions);

#ifdef __cplusplus
}
#endif
#endif
