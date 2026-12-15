#include "julia_lsp_scope.h"

int julia_lsp_scope_add(JuliaLspScopes *scopes, JuliaLspScopeKind kind, int parent, int node, uint32_t begin, uint32_t end) {
    int id = (int)scopes->len;
    JuliaLspScope scope = {
        .kind = kind, .parent = parent, .module = kind == JL_SCOPE_MODULE ? id : scopes->items[parent].module,
        .node = node, .b = begin, .e = end,
    };
    strmap_init(&scope.names, sizeof(int));
    strmap_init(&scope.declared_globals, sizeof(bool));
    array_push(scopes, scope);
    return id;
}

void julia_lsp_scopes_free(JuliaLspScopes *scopes) {
    for (size_t i = 0; i < scopes->len; ++i) {
        JuliaLspScope *scope = &scopes->items[i];
        strmap_free(&scope->names);
        strmap_free(&scope->declared_globals);
        strlist_free(&scope->usings);
        strlist_free(&scope->unknown_usings);
    }
    array_free(scopes);
}

int julia_lsp_scope_at(const JuliaLspScopes *scopes, uint32_t byte) {
    int best = 0;
    for (size_t i = 0; i < scopes->len; ++i) {
        const JuliaLspScope *scope = &scopes->items[i];
        const JuliaLspScope *current = &scopes->items[best];
        if (scope->b <= byte && byte <= scope->e && scope->e - scope->b <= current->e - current->b)
            best = (int)i;
    }
    return best;
}

int julia_lsp_scope_binding(const JuliaLspScope *scope, StrView name) {
    const int *variable = strmap_get(&scope->names, name);
    return variable ? *variable : -1;
}

void julia_lsp_scope_bind(JuliaLspScope *scope, StrView name, int variable) {
    *(int *)strmap_put(&scope->names, name, NULL) = variable;
}

int julia_lsp_scope_lookup(const JuliaLspScopes *scopes, int scope, StrView name) {
    for (int id = scope; id >= 0; id = scopes->items[id].parent) {
        const JuliaLspScope *current = &scopes->items[id];
        int variable = julia_lsp_scope_binding(current, name);
        if (variable >= 0) return variable;
        if (current->kind == JL_SCOPE_MODULE) break;
    }
    return -1;
}

void julia_lsp_scope_mark_eval(JuliaLspScopes *scopes, int scope) {
    for (int id = scope; id >= 0; id = scopes->items[id].parent) {
        JuliaLspScope *current = &scopes->items[id];
        current->has_eval = true;
        if (current->kind == JL_SCOPE_MODULE) break;
    }
}

bool julia_lsp_scope_uses(const StrList *usings, StrView name) {
    for (size_t i = 0; i < usings->len; ++i)
        if (sv_eq(str_view(&usings->items[i]), name)) return true;
    return false;
}
