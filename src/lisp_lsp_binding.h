#ifndef MEP_LISP_LSP_BINDING_H
#define MEP_LISP_LSP_BINDING_H

#include "lisp_lsp_call.h"
#include "lisp_lsp_lambda.h"
#include "lisp_lsp_package.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum LispBindingKind {
    LISP_BIND_GLOBAL, LISP_BIND_CONSTANT, LISP_BIND_GLOBAL_SYMBOL_MACRO, LISP_BIND_FUNCTION, LISP_BIND_MACRO,
    LISP_BIND_GENERIC, LISP_BIND_ACCESSOR, LISP_BIND_STRUCT_FN, LISP_BIND_SETF_FN, LISP_BIND_TYPE_NAME,
    LISP_BIND_LEXICAL, LISP_BIND_PARAM, LISP_BIND_SYMBOL_MACRO, LISP_BIND_LOCAL_FUNCTION, LISP_BIND_LOCAL_MACRO,
    LISP_BIND_BLOCK_NAME, LISP_BIND_TAG_NAME, LISP_BIND_LOOP_VAR,
} LispBindingKind;

typedef struct LispBinding {
    Str name, lambda_text, doc, origin;
    LispScopeNamespace ns;
    LispBindingKind kind;
    int node, scope, def_count;
    LispReaderRange range, def_range;
    LispLspLambdaShape shape;
    bool check_unused, ignored, ignorable, special, declared_special;
    bool conditional, has_shape, check_keys;
} LispBinding;

typedef struct LispBindingDiagnostic {
    LispReaderRange range;
    LispCallSeverity severity;
    const char *code;
    Str message;
} LispBindingDiagnostic;

typedef struct LispBindingIndex {
    LispScopeIndex scopes;
    ARRAY(LispBinding) bindings;
    ARRAY(LispBindingDiagnostic) diagnostics;
    LispPackageContext package;
} LispBindingIndex;

/** @brief Analyzes a parsed document and owns the resulting binding and diagnostic records. */
LispBindingIndex lisp_lsp_binding_index(const LispReaderTree *tree, const StrView *lines, size_t count);
LispBindingName lisp_lsp_binding_name_at(const void *bindings, int id);
void lisp_lsp_binding_index_free(LispBindingIndex *index);

#ifdef __cplusplus
}
#endif
#endif
