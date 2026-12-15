#ifndef MEP_C_LSP_BINDING_H
#define MEP_C_LSP_BINDING_H

#include "c_lsp_scope.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum CLspBindingKind {
    C_LSP_BIND_FUNCTION,
    C_LSP_BIND_VARIABLE,
    C_LSP_BIND_PARAMETER,
    C_LSP_BIND_TYPEDEF,
    C_LSP_BIND_ENUM_CONSTANT,
} CLspBindingKind;

typedef struct CLspBinding {
    StrView name;
    CLspBindingKind kind;
    const CType *type;
    CPos pos;
    int name_end_col;
    unsigned flags;
    bool is_definition, used, reported;
    int scope;
    Str detail;
    const CNode *node;
    Str path;
} CLspBinding;

typedef ARRAY(CLspBinding) CLspBindings;

// Records borrow names and types from the nodes and own their display strings.
void c_lsp_binding_make(CLspBinding *out, const CNode *node, CLspBindingKind kind, unsigned flags, StrView path);
void c_lsp_binding_enumerator(CLspBinding *out, const CNode *tag, const CNode *node, StrView path);
void c_lsp_binding_define(CLspBinding *binding, const CNode *node, unsigned flags);
// Append and declare take ownership of the binding's path and detail.
size_t c_lsp_binding_append(CLspBindings *bindings, CLspBinding binding);
size_t c_lsp_binding_declare(CLspBindings *bindings, CLspScopes *scopes, CLspBinding binding);
void c_lsp_bindings_clear(CLspBindings *bindings);
void c_lsp_bindings_free(CLspBindings *bindings);

typedef void (*CLspVisitFileBinding)(void *context, const CNode *node, CLspBindingKind kind,
                                    unsigned flags, bool definition);
// Before each declaration's bindings, call visit_declaration for its tags.
void c_lsp_visit_file_bindings(const CNode *unit, void *context, CLspVisitFileBinding visit,
                               CLspVisitLocalDeclaration visit_declaration);

typedef struct CLspBindingTarget {
    const CNode *node;
    bool local, parameter;
} CLspBindingTarget;

// Finds one name without building a full symbol table.
CLspBindingTarget c_lsp_binding_target(const CNode *unit, const CNode *function, CPos cursor, StrView name);

#ifdef __cplusplus
}
#endif
#endif
