#include "r_lsp_scope.h"

#include "r_lsp_vocab.h"

static const RAstNode *node_at(const RAst *ast, int index) {
    static const RAstNode empty = {0};
    return index >= 0 && (size_t)index < ast->nodes.len ? &ast->nodes.items[index] : &empty;
}

int r_lsp_scope_add(RScopeTable *table, int parent, RLexRange range) {
    int index = (int)table->scopes.len;
    RScope scope = {.parent = parent, .range = range};
    strmap_init(&scope.names, sizeof(int));
    array_push(&table->scopes, scope);
    return index;
}

int r_lsp_scope_at(const RScopeTable *table, int line, int col) {
    int best = 0;
    for (size_t i = 1; i < table->scopes.len; ++i) {
        RLexRange candidate = table->scopes.items[i].range, chosen = table->scopes.items[best].range;
        if (r_lsp_range_contains(candidate, line, col) &&
            (candidate.line > chosen.line || (candidate.line == chosen.line && candidate.col >= chosen.col))) {
            best = (int)i;
        }
    }
    return best;
}

int r_lsp_lookup(const RScopeTable *table, StrView name, int scope) {
    for (int index = scope; index >= 0; index = table->scopes.items[index].parent) {
        const int *binding = strmap_get(&table->scopes.items[index].names, name);
        if (binding) return *binding;
    }
    return -1;
}

void r_lsp_bind(RScopeTable *table, StrView name, RLexRange range, RBindKind kind, int value, int scope) {
    if (!name.len) return;
    bool added;
    int *slot = strmap_put(&table->scopes.items[scope].names, name, &added);
    if (!added) {
        RBinding *binding = &table->bindings.items[*slot];
        binding->reassigned = true;
        if (binding->kind == R_BIND_VARIABLE && kind == R_BIND_FUNCTION) {
            binding->kind = kind;
            binding->value_node = value;
        }
        return;
    }
    *slot = (int)table->bindings.len;
    RBinding binding = {.name = str_from(name), .range = range, .kind = kind, .value_node = value, .scope = scope};
    array_push(&table->bindings, binding);
}

static void bind_target(RScopeTable *table, const RAst *ast, int target, int value, int scope) {
    const RAstNode *node = node_at(ast, target);
    if (node->kind != R_AST_IDENT) return;
    RBindKind kind = node_at(ast, value)->kind == R_AST_FUNCTION ? R_BIND_FUNCTION : R_BIND_VARIABLE;
    r_lsp_bind(table, str_view(&node->text), node->range, kind, value, scope);
}

void r_lsp_collect_bindings(RScopeTable *table, const RAst *ast, int index, int scope) {
    if (index < 0) return;
    const RAstNode *node = node_at(ast, index);
    if (node->kind == R_AST_FUNCTION) return;
    if (node->kind == R_AST_BINARY && node->kids.len == 2) {
        StrView op = str_view(&node->text);
        int left = node->kids.items[0], right = node->kids.items[1];
        if (sv_eq_cstr(op, "<-") || sv_eq_cstr(op, "=") || sv_eq_cstr(op, ":=")) {
            bind_target(table, ast, left, right, scope);
        } else if (sv_eq_cstr(op, "->") || sv_eq_cstr(op, "->>")) {
            bind_target(table, ast, right, left, scope);
        } else if (sv_eq_cstr(op, "<<-")) {
            const RAstNode *target = node_at(ast, left);
            if (target->kind == R_AST_IDENT && r_lsp_lookup(table, str_view(&target->text), scope) < 0) {
                bind_target(table, ast, left, right, 0);
            }
        }
    } else if (node->kind == R_AST_FOR && node->kids.len) {
        const RAstNode *var = node_at(ast, node->kids.items[0]);
        if (var->kind == R_AST_IDENT) r_lsp_bind(table, str_view(&var->text), var->range, R_BIND_LOOP, -1, scope);
    } else if (node->kind == R_AST_CALL && node->kids.len && node->args.len) {
        const RAstNode *callee = node_at(ast, node->kids.items[0]);
        const RAstNode *name = node_at(ast, node->args.items[0].value);
        if (callee->kind == R_AST_IDENT && sv_eq_cstr(str_view(&callee->text), "assign") && name->kind == R_AST_STR) {
            int value = node->args.len > 1 ? node->args.items[1].value : -1;
            r_lsp_bind(table, str_view(&name->text), name->range, R_BIND_VARIABLE, value, scope);
        }
    }
    for (size_t i = 0; i < node->kids.len; ++i) r_lsp_collect_bindings(table, ast, node->kids.items[i], scope);
    for (size_t i = 0; i < node->args.len; ++i) r_lsp_collect_bindings(table, ast, node->args.items[i].value, scope);
}

RAstIndices r_lsp_scope_sorted_bindings(const RScopeTable *table, int scope) {
    const StrMap *names = &table->scopes.items[scope].names;
    RAstIndices indices = {0};
    size_t count = strmap_len(names);
    if (count) {
        size_t *order = strmap_sorted_order(names);
        array_reserve(&indices, count);
        for (size_t i = 0; i < count; ++i) array_push(&indices, *(const int *)strmap_value_at(names, order[i]));
        free(order);
    }
    return indices;
}

int r_lsp_record_use(RScopeTable *table, StrView name, RLexRange range, int scope, bool write) {
    int index = r_lsp_lookup(table, name, scope);
    if (index >= 0 && !write) table->bindings.items[index].used = true;
    RNameUse use = {str_from(name), range, index, write};
    array_push(&table->uses, use);
    return index;
}

const RNameUse *r_lsp_use_at(const RScopeTable *table, int line, int col) {
    for (size_t i = 0; i < table->uses.len; ++i) {
        const RNameUse *use = &table->uses.items[i];
        if (r_lsp_range_contains(use->range, line, col)) return use;
    }
    return NULL;
}

void r_lsp_scope_table_free(RScopeTable *table) {
    for (size_t i = 0; i < table->scopes.len; ++i) strmap_free(&table->scopes.items[i].names);
    for (size_t i = 0; i < table->bindings.len; ++i) str_free(&table->bindings.items[i].name);
    for (size_t i = 0; i < table->uses.len; ++i) str_free(&table->uses.items[i].name);
    array_free(&table->uses);
    array_free(&table->scopes);
    array_free(&table->bindings);
}

static StrView literal_name(const RAst *ast, int index) {
    const RAstNode *node = node_at(ast, index);
    return node->kind == R_AST_STR || node->kind == R_AST_IDENT ? str_view(&node->text) : (StrView){0};
}

bool r_lsp_environment_opaque(const RAst *ast) {
    static const char *const loader_calls[] = {
        "source", "sys.source", "source_url", "sourceCpp", "attach", "load", "load_all", "list2env",
        "environment<-", "eval", "evalq", "get", "get0", "mget", "attachNamespace", "use",
    };
    for (size_t i = 0; i < ast->nodes.len; ++i) {
        const RAstNode *node = &ast->nodes.items[i];
        if (node->kind != R_AST_CALL || !node->kids.len) continue;
        const RAstNode *callee = node_at(ast, node->kids.items[0]);
        StrView name = str_view(&callee->text);
        if (callee->kind != R_AST_IDENT) {
            if (callee->kind != R_AST_BINARY || callee->kids.len != 2 ||
                !(sv_eq_cstr(name, "::") || sv_eq_cstr(name, ":::"))) continue;
            name = str_view(&node_at(ast, callee->kids.items[1])->text);
        }
        if (sv_eq_cstr(name, "library") || sv_eq_cstr(name, "require")) {
            StrView package = node->args.len ? literal_name(ast, node->args.items[0].value) : (StrView){0};
            if (!r_lsp_is_base_package(package)) return true;
            continue;
        }
        for (size_t j = 0; j < sizeof(loader_calls) / sizeof(loader_calls[0]); ++j) {
            if (sv_eq_cstr(name, loader_calls[j])) return true;
        }
        if (sv_eq_cstr(name, "assign") &&
            (!node->args.len || !literal_name(ast, node->args.items[0].value).len)) return true;
    }
    return false;
}
