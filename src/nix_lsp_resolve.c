// Scope and name resolution following Nix's bindVars rules.
#include "nix_lsp_resolve.h"

typedef NixAstNode Node;
typedef NixScope Scope;
typedef NixDef Def;
typedef NixUse Use;

typedef ARRAY(NixDeclSite) DeclSites;

static uint64_t node_key(const Node *node) { return (uint64_t)(uintptr_t)node; }

NixScope *nix_lsp_scope_of(const NixLspIndex *index, const Node *node) {
    NixScope *const *slot = intmap_get(&index->scope_of, node_key(node));
    return slot ? *slot : NULL;
}

const NixUse *nix_lsp_use_of(const NixLspIndex *index, const Node *node) {
    const size_t *slot = intmap_get(&index->use_of_var, node_key(node));
    return slot ? &index->uses.items[*slot] : NULL;
}

NixDef *nix_lsp_scope_find(const Scope *scope, StrView name) {
    Def *const *slot = strmap_get(&scope->vars, name);
    return slot ? *slot : NULL;
}

static Scope *new_scope(NixLspIndex *index, NixScopeKind kind, Node *node, Scope *up, int start, int end) {
    Scope *scope = arena_alloc(&index->arena, sizeof(*scope));
    *scope = (Scope){.kind = kind, .node = node, .up = up, .start = start, .end = end};
    strmap_init(&scope->vars, sizeof(Def *));
    array_push(&index->scopes, scope);
    if (node) *(Scope **)intmap_put(&index->scope_of, node_key(node), NULL) = scope;
    return scope;
}

static Def *new_def(NixLspIndex *index, NixDefKind kind, StrView name, int start, int end, Scope *scope, Node *owner) {
    Def *def = arena_alloc(&index->arena, sizeof(*def));
    *def = (Def){.kind = kind, .name = name, .name_start = start, .name_end = end, .owner = owner, .scope = scope};
    array_push(&index->defs, def);
    if (name.len) {
        bool added;
        Def **slot = strmap_put(&scope->vars, name, &added);
        if (added || kind == NIX_DEF_BUILTIN) *slot = def;
    }
    return def;
}

static void append_site(StrMap *sites, const NixAstAttrName *name) {
    DeclSites *list = strmap_put(sites, name->name, NULL);
    array_push(list, ((NixDeclSite){name->start, name->end}));
}

static void bind_attrs(NixLspIndex *index, Node *node, Scope *scope, NixDefKind kind) {
    StrMap sites;
    strmap_init(&sites, sizeof(DeclSites));
    for (size_t i = 0; i < node->bindings.len; ++i) {
        const NixAstBinding *binding = &node->bindings.items[i];
        const NixAstAttrNames path = binding->path;
        if (binding->kind == NIX_AST_BINDING_ASSIGN) {
            if (path.len && !path.items[0].dynamic && !path.items[0].missing) append_site(&sites, &path.items[0]);
        } else {
            for (size_t j = 0; j < path.len; ++j)
                if (!path.items[j].missing) append_site(&sites, &path.items[j]);
        }
    }
    for (size_t i = 0; i < node->attrs.len; ++i) {
        const NixAstAttrDef *attr = &node->attrs.items[i];
        Def *def = new_def(index, kind, attr->name, attr->name_start, attr->name_end, scope, node);
        def->value = attr->kind == NIX_AST_ATTR_DEF_PLAIN ? attr->value : NULL;
        def->attr_kind = attr->kind;
        def->binding_start = attr->pos;
        const DeclSites *found = strmap_get(&sites, attr->name);
        if (found) {
            array_reserve(&def->decl_sites, found->len);
            memcpy(def->decl_sites.items, found->items, found->len * sizeof(*found->items));
            def->decl_sites.len = found->len;
            def->name_start = found->items[0].start;
            def->name_end = found->items[0].end;
        } else {
            array_push(&def->decl_sites, ((NixDeclSite){attr->name_start, attr->name_end}));
        }
    }
    for (size_t i = 0; i < strmap_len(&sites); ++i) {
        DeclSites *list = strmap_value_at(&sites, i);
        array_free(list);
    }
    strmap_free(&sites);
}

static void lookup(NixLspIndex *index, StrView name, Node *var, int nix_offset, Scope *env, bool inherit_use) {
    Use use = {.var = var, .start = var ? var->start : 0, .end = var ? var->end : 0,
               .nix_offset = nix_offset, .inherit_use = inherit_use, .scope = env};
    bool any_with = false;
    for (Scope *scope = env; scope; scope = scope->up) {
        if (scope->kind == NIX_SCOPE_WITH) {
            any_with = true;
            continue;
        }
        use.def = nix_lsp_scope_find(scope, name);
        if (use.def) break;
    }
    if (!use.def && any_with) {
        use.dynamic = true;
        for (Scope *scope = env; scope; scope = scope->up)
            if (scope->kind == NIX_SCOPE_WITH) scope->with_used = true;
    }
    const size_t use_index = index->uses.len;
    if (use.def) array_push(&use.def->uses, (int)use_index);
    if (!use.def && !use.dynamic && var)
        array_push(&index->undefined, ((NixUndefined){nix_offset, (int)use_index}));
    if (var) *(size_t *)intmap_put(&index->use_of_var, node_key(var), NULL) = use_index;
    array_push(&index->uses, use);
}

static void implicit(NixLspIndex *index, const char *name, Scope *env) {
    lookup(index, sv_from_cstr(name), NULL, 0, env, false);
}

static void visit(NixLspIndex *index, Node *node, Scope *env);

static void visit_attr_values(NixLspIndex *index, const Node *node, Scope *inner, Scope *outer) {
    for (size_t i = 0; i < node->inherit_from.len; ++i) visit(index, node->inherit_from.items[i], inner);
    for (size_t i = 0; i < node->attrs.len; ++i) {
        const NixAstAttrDef *attr = &node->attrs.items[i];
        if (attr->kind == NIX_AST_ATTR_DEF_PLAIN)
            visit(index, attr->value, inner);
        else if (attr->kind == NIX_AST_ATTR_DEF_INHERITED && attr->value && !attr->value->missing)
            lookup(index, attr->value->name, attr->value, attr->value->start, outer, true);
    }
    for (size_t i = 0; i < node->dynamic_attrs.len; ++i) {
        const NixAstDynamicAttrDef *attr = &node->dynamic_attrs.items[i];
        visit(index, attr->name_expr, inner);
        visit(index, attr->value, inner);
    }
}

static void visit_lambda(NixLspIndex *index, Node *node, Scope *env) {
    Scope *scope = new_scope(index, NIX_SCOPE_LAMBDA, node, env, node->start, node->end);
    if (node->arg.len) {
        Def *arg = new_def(index, NIX_DEF_ARG, node->arg, node->arg_start, node->arg_end, scope, node);
        array_push(&arg->decl_sites, ((NixDeclSite){node->arg_start, node->arg_end}));
    }
    for (size_t i = 0; i < node->formals.len; ++i) {
        const NixAstFormal *formal = &node->formals.items[i];
        if (!formal->name.len || nix_lsp_scope_find(scope, formal->name)) continue;
        Def *def = new_def(index, NIX_DEF_FORMAL, formal->name, formal->start, formal->end, scope, node);
        def->value = formal->def;
        def->binding_start = formal->start;
        array_push(&def->decl_sites, ((NixDeclSite){formal->start, formal->end}));
    }
    for (size_t i = 0; i < node->formals.len; ++i) visit(index, node->formals.items[i].def, scope);
    visit(index, node->body, scope);
}

static void visit(NixLspIndex *index, Node *node, Scope *env) {
    if (!node) return;
    switch (node->kind) {
    case NIX_AST_VAR:
        if (!node->missing)
            lookup(index, node->name, node, node->nix_pos >= 0 ? node->nix_pos : node->start, env, false);
        return;
    case NIX_AST_ATTRS:
        if (node->recursive) {
            Scope *scope = new_scope(index, NIX_SCOPE_REC, node, env, node->start, node->end);
            bind_attrs(index, node, scope, NIX_DEF_REC);
            if (!node->old_let) array_push(&index->rec_sets, node);
            visit_attr_values(index, node, scope, env);
        } else {
            visit_attr_values(index, node, env, env);
        }
        return;
    case NIX_AST_LET: {
        Scope *scope = new_scope(index, NIX_SCOPE_LET, node, env, node->start, node->end);
        bind_attrs(index, node, scope, NIX_DEF_LET);
        array_push(&index->lets, node);
        visit_attr_values(index, node, scope, env);
        visit(index, node->body, scope);
        return;
    }
    case NIX_AST_LAMBDA:
        visit_lambda(index, node, env);
        return;
    case NIX_AST_WITH: {
        if (node->kids.len) visit(index, node->kids.items[0], env);
        const int body_start = node->body ? node->body->start : node->end;
        Scope *scope = new_scope(index, NIX_SCOPE_WITH, node, env, body_start, node->end);
        array_push(&index->withs, node);
        visit(index, node->body, scope);
        return;
    }
    case NIX_AST_SELECT:
    case NIX_AST_HAS_ATTR:
        visit(index, node->e, env);
        if (node->kind == NIX_AST_SELECT) visit(index, node->def, env);
        for (size_t i = 0; i < node->path.len; ++i) visit(index, node->path.items[i].expr, env);
        return;
    case NIX_AST_S_PATH:
        implicit(index, "__findFile", env);
        implicit(index, "__nixPath", env);
        return;
    case NIX_AST_URI:
        array_push(&index->uris, node);
        return;
    case NIX_AST_NEGATE:
        implicit(index, "__sub", env);
        break;
    case NIX_AST_BIN_OP: {
        const StrView op = node->text;
        if (sv_eq_cstr(op, "-")) implicit(index, "__sub", env);
        if (sv_eq_cstr(op, "*")) implicit(index, "__mul", env);
        if (sv_eq_cstr(op, "/")) implicit(index, "__div", env);
        if (sv_eq_cstr(op, "<") || sv_eq_cstr(op, ">") || sv_eq_cstr(op, "<=") || sv_eq_cstr(op, ">="))
            implicit(index, "__lessThan", env);
        break;
    }
    default:
        break;
    }
    for (size_t i = 0; i < node->kids.len; ++i) visit(index, node->kids.items[i], env);
    visit(index, node->body, env);
}

NixLspIndex *nix_lsp_resolve(Node *root, int source_size) {
    NixLspIndex *index = xcalloc(1, sizeof(*index));
    arena_init(&index->arena);
    intmap_init(&index->scope_of, sizeof(Scope *));
    intmap_init(&index->use_of_var, sizeof(size_t));

    Scope *global = new_scope(index, NIX_SCOPE_GLOBAL, NULL, NULL, 0, source_size);
    size_t count;
    const NixLspBuiltin *table = nix_lsp_builtin_table(&count);
    for (size_t i = 0; i < count; ++i) {
        const NixLspBuiltin *builtin = &table[i];
        const StrView name = sv_from_cstr(builtin->name);
        if (builtin->bare) new_def(index, NIX_DEF_BUILTIN, name, 0, 0, global, NULL)->builtin = builtin;
        if (builtin->dunder) {
            char *dunder = arena_alloc(&index->arena, name.len + 2);
            memcpy(dunder, "__", 2);
            memcpy(dunder + 2, name.ptr, name.len);
            new_def(index, NIX_DEF_BUILTIN, sv_make(dunder, name.len + 2), 0, 0, global, NULL)->builtin = builtin;
        }
    }
    visit(index, root, global);
    return index;
}

void nix_lsp_index_free(NixLspIndex *index) {
    if (!index) return;
    for (size_t i = 0; i < index->scopes.len; ++i) strmap_free(&index->scopes.items[i]->vars);
    for (size_t i = 0; i < index->defs.len; ++i) {
        Def *def = index->defs.items[i];
        array_free(&def->decl_sites);
        array_free(&def->uses);
    }
    array_free(&index->scopes);
    array_free(&index->defs);
    array_free(&index->uses);
    array_free(&index->uris);
    array_free(&index->withs);
    array_free(&index->lets);
    array_free(&index->rec_sets);
    array_free(&index->undefined);
    intmap_free(&index->scope_of);
    intmap_free(&index->use_of_var);
    arena_free(&index->arena);
    free(index);
}
