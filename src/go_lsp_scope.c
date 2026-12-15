#include "go_lsp_scope.h"

GoLspSym go_lsp_sym_init(GoLspSymKind kind) {
    return (GoLspSym){.kind = kind, .value_index = -1, .scope = -1};
}

void go_lsp_symbols_free(GoLspSymArray *symbols) {
    for (size_t i = 0; i < symbols->len; i++) {
        str_free(&symbols->items[i].name);
        str_free(&symbols->items[i].import_path);
    }
    array_free(symbols);
}

int go_lsp_symbol_push(GoLspSymArray *symbols, GoLspSym symbol, StrView name, StrView import_path) {
    symbol.name = str_from(name);
    symbol.import_path = str_from(import_path);
    int index = (int)symbols->len;
    array_push(symbols, symbol);
    return index;
}

void go_lsp_scopes_free(GoLspScopes *scopes) {
    for (size_t i = 0; i < scopes->len; i++) {
        strmap_free(&scopes->items[i].names);
    }
    array_free(scopes);
}

int go_lsp_scope_push(GoLspScopes *scopes, int parent, GoAstPos start, GoAstPos end) {
    GoLspScope scope = {.parent = parent, .start = start, .end = end};
    strmap_init(&scope.names, sizeof(int));
    int index = (int)scopes->len;
    array_push(scopes, scope);
    return index;
}

int go_lsp_scope_at(const GoLspScopes *scopes, int file_scope, GoAstPos pos) {
    int best = file_scope;
    GoAstPos best_start = 0;
    for (size_t i = (size_t)file_scope + 1; i < scopes->len; i++) {
        const GoLspScope *scope = &scopes->items[i];
        if (scope->start <= pos && pos <= scope->end && scope->start >= best_start) {
            best = (int)i;
            best_start = scope->start;
        }
    }
    return best;
}

int go_lsp_scope_get(const GoLspScope *scope, StrView name) {
    const int *symbol = strmap_get(&scope->names, name);
    return symbol ? *symbol : -1;
}

void go_lsp_scope_set(GoLspScope *scope, StrView name, int symbol) {
    int *slot = strmap_put(&scope->names, name, NULL);
    *slot = symbol;
}

int go_lsp_scope_lookup(const GoLspScopes *scopes, int block, StrView name) {
    while (block >= 0) {
        const GoLspScope *scope = &scopes->items[block];
        int symbol = go_lsp_scope_get(scope, name);
        if (symbol >= 0) return symbol;
        block = scope->parent;
    }
    return -1;
}

int go_lsp_scope_lookup_at(const GoLspScopes *scopes, const GoLspSymArray *symbols, int file_scope,
                           StrView name, GoAstPos pos) {
    for (int block = go_lsp_scope_at(scopes, file_scope, pos); block >= 0; block = scopes->items[block].parent) {
        int index = go_lsp_scope_get(&scopes->items[block], name);
        if (index < 0) continue;
        const GoLspSym *symbol = &symbols->items[index];
        if (symbol->local && symbol->pos > pos) continue;
        return index;
    }
    return -1;
}
