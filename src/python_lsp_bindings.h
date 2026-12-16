#ifndef MEP_PYTHON_LSP_BINDINGS_H
#define MEP_PYTHON_LSP_BINDINGS_H

#include "python_lsp_scope.h"



typedef enum {
    PY_BIND_IMPORT, PY_BIND_IMPORT_FROM, PY_BIND_FUNCTION, PY_BIND_CLASS, PY_BIND_PARAM,
    PY_BIND_VARIABLE, PY_BIND_FOR_TARGET, PY_BIND_WITH_VAR, PY_BIND_EXCEPT_NAME, PY_BIND_COMP_TARGET,
    PY_BIND_TYPE_ALIAS, PY_BIND_MATCH_CAPTURE,
} PythonBindKind;

typedef struct {
    size_t index, count;
} PythonUnpackStep;

typedef ARRAY(PythonUnpackStep) PythonUnpackPath;

typedef struct {
    Str name;
    PythonBindKind kind;
    PyPos pos;
    int end_col, scope;
    const PyNode *node;
    bool used, annotation_only, augmented, unpacked, conditional;
    Str detail, doc, type_name, import_module, import_symbol;
    const PyNode *value, *iterable;
    PythonUnpackPath value_path;
} PythonBinding;

typedef struct {
    Str name;
    PyPos pos;
    int end_col, scope, binding;
    bool soft;  // A name from a string annotation counts as a read but can be undefined.
} PythonUse;

typedef ARRAY(PythonBinding) PythonBindings;
typedef ARRAY(PythonUse) PythonUses;

typedef struct {
    PythonBindings bound;
    PythonUses reads;
} PythonBindingTable;

int python_binding_add(PythonBindingTable *table, PythonScopes *scopes, StrView name,
                       PythonBindKind kind, PyPos pos, int end_col, int scope, const PyNode *node,
                       bool conditional);
void python_use_add(PythonBindingTable *table, StrView name, PyPos pos, int end_col, int scope, bool soft);
void python_bindings_resolve(PythonBindingTable *table, const PythonScopes *scopes);
void python_bindings_mark_export(PythonBindingTable *table, const PythonScopes *scopes, StrView name);
typedef void (*PythonCollectTargetUse)(void *context, const PyNode *node, int scope);
void python_bind_target(PythonBindingTable *table, PythonScopes *scopes, const PyNode *target,
                        int scope, PythonBindKind kind, const PyNode *value, bool conditional,
                        PythonCollectTargetUse collect_use, void *context);
StrView python_annotation_type(const PyNode *node);
StrView python_infer_type(const PythonBindingTable *table, const PythonScopes *scopes, const PyNode *node, int scope);
void python_binding_table_free(PythonBindingTable *table);

#endif
