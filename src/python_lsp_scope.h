#ifndef MEP_PYTHON_LSP_SCOPE_H
#define MEP_PYTHON_LSP_SCOPE_H

#include "base/map.h"
#include "python_nodes.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    PY_SCOPE_MODULE, PY_SCOPE_CLASS, PY_SCOPE_FUNCTION, PY_SCOPE_LAMBDA, PY_SCOPE_COMPREHENSION,
} PythonScopeKind;

typedef ARRAY(int) PythonBindingIndices;

typedef struct {
    PythonScopeKind kind;
    int parent;
    const PyNode *node;
    PyPos start, end;
    PythonBindingIndices bindings;
    StrMap by_name, global_names;
} PythonScope;

typedef ARRAY(PythonScope) PythonScopes;

int python_scope_push(PythonScopes *scopes, PythonScopeKind kind, int parent,
                      const PyNode *node, PyPos start, PyPos end);
void python_scopes_free(PythonScopes *scopes);
int python_scope_at(const PythonScopes *scopes, PyPos pos);
int python_scope_resolve(const PythonScopes *scopes, int scope, StrView name, bool own_scope);
int python_scope_binding_owner(const PythonScopes *scopes, int scope, StrView name);
void python_scope_declare_outer(PythonScopes *scopes, int scope, StrView name);
void python_scope_record_binding(PythonScopes *scopes, int scope, StrView name, int index);
PythonBindingIndices python_scope_visible(const PythonScopes *scopes, int scope);
void python_binding_indices_free(PythonBindingIndices *indices);

#ifdef __cplusplus
}
#endif
#endif
