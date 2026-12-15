#include "python_lsp_scope.h"

int python_scope_push(PythonScopes *scopes, PythonScopeKind kind, int parent,
                      const PyNode *node, PyPos start, PyPos end) {
    PythonScope scope = {.kind = kind, .parent = parent, .node = node, .start = start, .end = end};
    strmap_init(&scope.by_name, sizeof(int));
    strmap_init(&scope.global_names, sizeof(bool));
    int index = (int)scopes->len;
    array_push(scopes, scope);
    return index;
}

void python_scopes_free(PythonScopes *scopes) {
    for (size_t i = 0; i < scopes->len; ++i) {
        PythonScope *scope = &scopes->items[i];
        array_free(&scope->bindings);
        strmap_free(&scope->by_name);
        strmap_free(&scope->global_names);
    }
    array_free(scopes);
}

static bool inside(PyPos pos, PyPos start, PyPos end) {
    if (pos.line < start.line || pos.line > end.line) return false;
    if (pos.line == start.line && pos.col < start.col) return false;
    return pos.line != end.line || pos.col <= end.col;
}

int python_scope_at(const PythonScopes *scopes, PyPos pos) {
    int best = 0;
    PyPos best_start = {-1, -1};
    for (size_t i = 1; i < scopes->len; ++i) {
        const PythonScope *scope = &scopes->items[i];
        if (!inside(pos, scope->start, scope->end)) continue;
        if (scope->start.line > best_start.line ||
            (scope->start.line == best_start.line && scope->start.col >= best_start.col)) {
            best_start = scope->start;
            best = (int)i;
        }
    }
    return best;
}

static bool scope_visible(const PythonScope *scope, bool own_scope) {
    // A class body sees its own names. A method cannot see them as bare names.
    return own_scope || scope->kind != PY_SCOPE_CLASS;
}

int python_scope_resolve(const PythonScopes *scopes, int index, StrView name, bool own_scope) {
    while (index >= 0) {
        const PythonScope *scope = &scopes->items[index];
        if (scope_visible(scope, own_scope)) {
            const int *binding = strmap_get(&scope->by_name, name);
            if (binding) return *binding;
        }
        index = scope->parent;
        own_scope = false;
    }
    return -1;
}

int python_scope_binding_owner(const PythonScopes *scopes, int index, StrView name) {
    const PythonScope *scope = &scopes->items[index];
    while (scope->parent >= 0 && strmap_has(&scope->global_names, name)) {
        index = scope->parent;
        scope = &scopes->items[index];
    }
    return index;
}

void python_scope_declare_outer(PythonScopes *scopes, int index, StrView name) {
    strmap_put(&scopes->items[index].global_names, name, NULL);
}

void python_scope_record_binding(PythonScopes *scopes, int index, StrView name, int binding) {
    PythonScope *scope = &scopes->items[index];
    array_push(&scope->bindings, binding);
    *(int *)strmap_put(&scope->by_name, name, NULL) = binding;
}

PythonBindingIndices python_scope_visible(const PythonScopes *scopes, int index) {
    PythonBindingIndices bindings = {0};
    bool own_scope = true;
    while (index >= 0) {
        const PythonScope *scope = &scopes->items[index];
        if (scope_visible(scope, own_scope)) {
            size_t *order = strmap_sorted_order(&scope->by_name);
            for (size_t i = 0; i < strmap_len(&scope->by_name); ++i) {
                const int *binding = strmap_value_at(&scope->by_name, order[i]);
                array_push(&bindings, *binding);
            }
            free(order);
        }
        index = scope->parent;
        own_scope = false;
    }
    return bindings;
}

void python_binding_indices_free(PythonBindingIndices *indices) { array_free(indices); }
