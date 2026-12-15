#include "python_lsp_collect.h"

#include "python_lexer.h"
#include "python_lsp_vocab.h"

typedef struct {
    PythonLspSource source;
    PythonScopes *scopes;
    PythonBindingTable *bindings;
    PythonAttributeUses *attributes;
    StrList exported;
    bool *star_import, *dynamic_namespace;
    int conditional_depth;
} Collector;

static void collect_expression(Collector *ctx, const PyNode *node, int scope);
static void collect_suite(Collector *ctx, const PyNodeArray *body, int scope);

static void expression_list(Collector *ctx, const PyNodeArray *list, int scope) {
    for (size_t i = 0; i < list->len; ++i) collect_expression(ctx, list->items[i], scope);
}

static void target_use(void *context, const PyNode *node, int scope) {
    collect_expression(context, node, scope);
}

static void bind_target(Collector *ctx, const PyNode *target, int scope,
                        PythonBindKind kind, const PyNode *value) {
    python_bind_target(ctx->bindings, ctx->scopes, target, scope, kind, value, ctx->conditional_depth > 0, target_use, ctx);
}

static void collect_lambda(Collector *ctx, const PyNode *node, int scope) {
    for (size_t i = 0; i < node->params.len; ++i) {
        expression_list(ctx, &node->params.items[i]->kids, scope);
    }
    int inner = python_scope_push(ctx->scopes, PY_SCOPE_LAMBDA, scope, node, node->start, node->end);
    for (size_t i = 0; i < node->params.len; ++i) {
        const PyNode *param = node->params.items[i];
        StrView name = str_view(&param->name);
        python_binding_add(ctx->bindings, ctx->scopes, name, PY_BIND_PARAM, param->name_pos,
                           param->name_pos.col + (int)name.len, inner, param, ctx->conditional_depth > 0);
    }
    expression_list(ctx, &node->kids, inner);
}

static void collect_comprehension(Collector *ctx, const PyNode *node, int scope) {
    int inner = python_scope_push(ctx->scopes, PY_SCOPE_COMPREHENSION, scope, node, node->start, node->end);
    bool outermost = true;
    // The first iterable is evaluated outside the comprehension's scope.
    for (size_t i = 0; i < node->kids.len; ++i) {
        const PyNode *clause = node->kids.items[i];
        if (clause->kind != PY_NODE_COMPREHENSION) continue;
        if (outermost && clause->kids.len) collect_expression(ctx, clause->kids.items[0], scope);
        for (size_t j = 0; j < clause->targets.len; ++j) {
            bind_target(ctx, clause->targets.items[j], inner, PY_BIND_COMP_TARGET, NULL);
        }
        outermost = false;
    }
    outermost = true;
    for (size_t i = 0; i < node->kids.len; ++i) {
        const PyNode *child = node->kids.items[i];
        if (child->kind != PY_NODE_COMPREHENSION) {
            collect_expression(ctx, child, inner);
        } else {
            for (size_t j = outermost ? 1 : 0; j < child->kids.len; ++j) {
                collect_expression(ctx, child->kids.items[j], inner);
            }
            outermost = false;
        }
    }
}

static void collect_named_expression(Collector *ctx, const PyNode *node, int scope) {
    expression_list(ctx, &node->kids, scope);
    // A walrus assignment binds outside any surrounding comprehension.
    int owner = scope;
    const PythonScope *current = &ctx->scopes->items[owner];
    while (current->kind == PY_SCOPE_COMPREHENSION && current->parent >= 0) {
        owner = current->parent;
        current = &ctx->scopes->items[owner];
    }
    const PyNode *value = node->kids.len ? node->kids.items[0] : NULL;
    for (size_t i = 0; i < node->targets.len; ++i) {
        bind_target(ctx, node->targets.items[i], owner, PY_BIND_VARIABLE, value);
    }
}

static bool dynamic_call(const PyNode *node) {
    if (!node->kids.len || node->kids.items[0]->kind != PY_NODE_NAME) return false;
    StrView name = str_view(&node->kids.items[0]->name);
    return sv_eq_cstr(name, "globals") || sv_eq_cstr(name, "locals") || sv_eq_cstr(name, "vars") ||
           sv_eq_cstr(name, "eval") || sv_eq_cstr(name, "exec");
}

static void collect_expression(Collector *ctx, const PyNode *node, int scope) {
    if (!node) return;
    switch (node->kind) {
    case PY_NODE_NAME: {
        StrView name = str_view(&node->name);
        python_use_add(ctx->bindings, name, node->start, node->start.col + (int)name.len, scope, false);
        return;
    }
    case PY_NODE_ATTRIBUTE: {
        const PyNode *owner = node->kids.len ? node->kids.items[0] : NULL;
        collect_expression(ctx, owner, scope);
        PythonAttributeUse use = {
            .owner_text = python_lsp_node_text(ctx->source, owner), .name = str_from(str_view(&node->name)),
            .pos = node->name_pos,
        };
        array_push(ctx->attributes, use);
        return;
    }
    case PY_NODE_LAMBDA:
        collect_lambda(ctx, node, scope);
        return;
    case PY_NODE_LIST_COMP:
    case PY_NODE_SET_COMP:
    case PY_NODE_DICT_COMP:
    case PY_NODE_GENERATOR_EXP:
        collect_comprehension(ctx, node, scope);
        return;
    case PY_NODE_NAMED_EXPR:
        collect_named_expression(ctx, node, scope);
        return;
    case PY_NODE_CALL:
        if (dynamic_call(node)) *ctx->dynamic_namespace = true;
        expression_list(ctx, &node->kids, scope);
        return;
    default:
        break;
    }
    expression_list(ctx, &node->kids, scope);
    expression_list(ctx, &node->targets, scope);
    expression_list(ctx, &node->params, scope);
    collect_suite(ctx, &node->body, scope);
}

static void note_forward_refs(PythonBindingTable *table, const PyNode *node, int scope) {
    if (!node) return;
    if (node->kind == PY_NODE_STR) {
        StrView text = str_view(&node->str_value);
        size_t i = 0;
        while (i < text.len) {
            if (!python_is_ident_start((unsigned char)text.ptr[i])) {
                ++i;
                continue;
            }
            size_t begin = i;
            while (i < text.len && python_is_ident_char((unsigned char)text.ptr[i])) ++i;
            StrView name = sv_sub(text, begin, i - begin);
            if (!python_is_keyword(name)) python_use_add(table, name, node->start, node->end.col, scope, true);
            // Only the head of a dotted path is read.
            while (i < text.len && (text.ptr[i] == '.' || python_is_ident_char((unsigned char)text.ptr[i]))) ++i;
        }
        return;
    }
    const PyNodeArray *groups[] = {&node->kids, &node->targets};
    for (size_t i = 0; i < sizeof(groups) / sizeof(groups[0]); ++i) {
        const PyNodeArray *children = groups[i];
        for (size_t j = 0; j < children->len; ++j) note_forward_refs(table, children->items[j], scope);
    }
}

void python_attribute_uses_free(PythonAttributeUses *uses) {
    for (size_t i = 0; i < uses->len; ++i) {
        str_free(&uses->items[i].owner_text);
        str_free(&uses->items[i].name);
    }
    array_free(uses);
}

static int bind(Collector *ctx, StrView name, PythonBindKind kind, PyPos pos, int end_col, int scope,
                const PyNode *node) {
    return python_binding_add(ctx->bindings, ctx->scopes, name, kind, pos, end_col, scope, node,
                              ctx->conditional_depth > 0);
}

static int bind_name(Collector *ctx, const PyNode *node, PythonBindKind kind, PyPos pos, int scope) {
    StrView name = str_view(&node->name);
    return bind(ctx, name, kind, pos, pos.col + (int)name.len, scope, node);
}

static void collect_branch(Collector *ctx, const PyNodeArray *body, int scope) {
    ++ctx->conditional_depth;
    collect_suite(ctx, body, scope);
    --ctx->conditional_depth;
}

static void collect_function(Collector *ctx, const PyNode *node, int scope) {
    expression_list(ctx, &node->decorators, scope);
    // Evaluate defaults and annotations in the defining scope.
    for (size_t i = 0; i < node->params.len; ++i) {
        const PyNode *param = node->params.items[i];
        expression_list(ctx, &param->kids, scope);
        if (param->kids.len) note_forward_refs(ctx->bindings, param->kids.items[0], scope);
    }
    for (size_t i = 0; i < node->kids.len; ++i) {
        collect_expression(ctx, node->kids.items[i], scope);
        note_forward_refs(ctx->bindings, node->kids.items[i], scope);
    }
    int index = bind_name(ctx, node, PY_BIND_FUNCTION, node->name_pos, scope);
    if (index >= 0) {
        PythonBinding *binding = &ctx->bindings->bound.items[index];
        binding->detail = python_lsp_function_signature(ctx->source, node);
        binding->doc = str_from(python_lsp_docstring(node));
    }
    int inner = python_scope_push(ctx->scopes, PY_SCOPE_FUNCTION, scope, node, node->start, node->end);
    for (size_t i = 0; i < node->params.len; ++i) {
        const PyNode *param = node->params.items[i];
        int parameter = bind_name(ctx, param, PY_BIND_PARAM, param->name_pos, inner);
        if (parameter >= 0 && param->kids.len && param->kids.items[0]->kind != PY_NODE_PLACEHOLDER) {
            PythonBinding *binding = &ctx->bindings->bound.items[parameter];
            const PyNode *annotation = param->kids.items[0];
            binding->detail = python_lsp_node_text(ctx->source, annotation);
            binding->type_name = str_from(python_annotation_type(annotation));
        }
    }
    collect_suite(ctx, &node->body, inner);
}

static void collect_class(Collector *ctx, const PyNode *node, int scope) {
    expression_list(ctx, &node->decorators, scope);
    expression_list(ctx, &node->kids, scope);
    int index = bind_name(ctx, node, PY_BIND_CLASS, node->name_pos, scope);
    if (index >= 0) {
        PythonBinding *binding = &ctx->bindings->bound.items[index];
        for (size_t i = 0; i < node->kids.len; ++i) {
            const PyNode *base = node->kids.items[i];
            if (base->kind == PY_NODE_KEYWORD) continue;
            if (binding->detail.len) str_append(&binding->detail, SV_LIT(", "));
            Str text = python_lsp_node_text(ctx->source, base);
            str_append(&binding->detail, str_view(&text));
            str_free(&text);
        }
        if (binding->detail.len) {
            str_insert(&binding->detail, 0, SV_LIT("("));
            str_push(&binding->detail, ')');
        }
        binding->doc = str_from(python_lsp_docstring(node));
    }
    int inner = python_scope_push(ctx->scopes, PY_SCOPE_CLASS, scope, node, node->start, node->end);
    collect_suite(ctx, &node->body, inner);
}

static void bind_targets(Collector *ctx, const PyNodeArray *targets, int scope,
                         PythonBindKind kind, const PyNode *value) {
    for (size_t i = 0; i < targets->len; ++i) bind_target(ctx, targets->items[i], scope, kind, value);
}

static void collect_exports(Collector *ctx, const PyNode *node, int scope) {
    if (scope != 0 || !node->targets.len || !node->kids.len) return;
    const PyNode *target = node->targets.items[0], *value = node->kids.items[0];
    if (target->kind != PY_NODE_NAME || !sv_eq_cstr(str_view(&target->name), "__all__")) return;
    if (value->kind != PY_NODE_LIST && value->kind != PY_NODE_TUPLE) return;
    for (size_t i = 0; i < value->kids.len; ++i) {
        const PyNode *item = value->kids.items[i];
        if (item->kind == PY_NODE_STR) strlist_push(&ctx->exported, str_view(&item->str_value));
    }
}

static void collect_augmented(Collector *ctx, const PyNodeArray *targets, int scope) {
    for (size_t i = 0; i < targets->len; ++i) {
        const PyNode *target = targets->items[i];
        if (target->kind == PY_NODE_NAME) {
            StrView name = str_view(&target->name);
            python_use_add(ctx->bindings, name, target->start, target->start.col + (int)name.len, scope, false);
            int index = bind_name(ctx, target, PY_BIND_VARIABLE, target->start, scope);
            if (index >= 0) ctx->bindings->bound.items[index].augmented = true;
        } else {
            collect_expression(ctx, target, scope);
        }
    }
}

static void collect_annotated(Collector *ctx, const PyNode *node, int scope) {
    const PyNode *annotation = node->kids.len ? node->kids.items[0] : NULL;
    const PyNode *value = node->kids.len > 1 ? node->kids.items[1] : NULL;
    note_forward_refs(ctx->bindings, annotation, scope);
    for (size_t i = 0; i < node->targets.len; ++i) {
        size_t before = ctx->bindings->bound.len;
        bind_target(ctx, node->targets.items[i], scope, PY_BIND_VARIABLE, value);
        for (size_t j = before; j < ctx->bindings->bound.len; ++j) {
            PythonBinding *binding = &ctx->bindings->bound.items[j];
            binding->annotation_only = !value;
            if (annotation) {
                binding->detail = python_lsp_node_text(ctx->source, annotation);
                if (!binding->type_name.len) str_set(&binding->type_name, python_annotation_type(annotation));
            }
        }
    }
}

static void collect_import(Collector *ctx, const PyNode *node, int scope) {
    bool from = node->kind == PY_NODE_IMPORT_FROM;
    for (size_t i = 0; i < node->kids.len; ++i) {
        const PyNode *alias = node->kids.items[i];
        StrView name = str_view(&alias->name), as = str_view(&alias->str_value);
        if (from && sv_eq_cstr(name, "*")) {
            *ctx->star_import = true;
            continue;
        }
        StrView bound = as.len ? as : from ? name : sv_sub(name, 0, sv_find_char(name, '.', 0));
        PyPos pos = as.len ? (PyPos){alias->end.line, alias->end.col - (int)as.len} : alias->name_pos;
        int index = bind(ctx, bound, from ? PY_BIND_IMPORT_FROM : PY_BIND_IMPORT, pos,
                         pos.col + (int)bound.len, scope, alias);
        if (index < 0) continue;
        PythonBinding *binding = &ctx->bindings->bound.items[index];
        if (from) {
            StrView module = str_view(&node->name);
            binding->import_module = str_from(module);
            binding->import_symbol = str_from(name);
            binding->detail = str_from_cstr("from ");
            str_append(&binding->detail, module);
            str_append(&binding->detail, SV_LIT(" import "));
            str_append(&binding->detail, name);
            Str submodule = str_from(module);
            str_push(&submodule, '.');
            str_append(&submodule, name);
            if (python_lsp_module_members(str_view(&submodule)).len) {
                binding->type_name = str_from_cstr("module:");
                str_append(&binding->type_name, str_view(&submodule));
            }
            str_free(&submodule);
        } else {
            binding->import_module = str_from(name);
            binding->detail = str_from_cstr("module ");
            str_append(&binding->detail, name);
            binding->type_name = str_from_cstr("module:");
            str_append(&binding->type_name, as.len ? name : bound);
        }
    }
}

static void collect_statement(Collector *ctx, const PyNode *node, int scope) {
    if (!node) return;
    switch (node->kind) {
    case PY_NODE_FUNCTION_DEF: collect_function(ctx, node, scope); return;
    case PY_NODE_CLASS_DEF: collect_class(ctx, node, scope); return;
    case PY_NODE_ASSIGN:
    case PY_NODE_AUG_ASSIGN:
    case PY_NODE_ANN_ASSIGN:
        expression_list(ctx, &node->kids, scope);
        if (node->kind == PY_NODE_ASSIGN) {
            bind_targets(ctx, &node->targets, scope, PY_BIND_VARIABLE, node->kids.len ? node->kids.items[0] : NULL);
            collect_exports(ctx, node, scope);
        } else if (node->kind == PY_NODE_AUG_ASSIGN) {
            collect_augmented(ctx, &node->targets, scope);
        } else {
            collect_annotated(ctx, node, scope);
        }
        return;
    case PY_NODE_FOR:
    case PY_NODE_WHILE:
    case PY_NODE_IF:
        expression_list(ctx, &node->kids, scope);
        if (node->kind == PY_NODE_FOR) {
            bind_targets(ctx, &node->targets, scope, PY_BIND_FOR_TARGET, node->kids.len ? node->kids.items[0] : NULL);
        }
        collect_branch(ctx, &node->body, scope);
        collect_branch(ctx, &node->orelse, scope);
        return;
    case PY_NODE_WITH:
        for (size_t i = 0; i < node->kids.len; ++i) {
            const PyNode *item = node->kids.items[i];
            expression_list(ctx, &item->kids, scope);
            bind_targets(ctx, &item->targets, scope, PY_BIND_WITH_VAR, item->kids.len ? item->kids.items[0] : NULL);
        }
        collect_suite(ctx, &node->body, scope);
        return;
    case PY_NODE_TRY:
        collect_branch(ctx, &node->body, scope);
        for (size_t i = 0; i < node->handlers.len; ++i) {
            const PyNode *handler = node->handlers.items[i];
            expression_list(ctx, &handler->kids, scope);
            bind(ctx, str_view(&handler->name), PY_BIND_EXCEPT_NAME, handler->start, handler->start.col, scope, handler);
            collect_branch(ctx, &handler->body, scope);
        }
        collect_branch(ctx, &node->orelse, scope);
        collect_branch(ctx, &node->finalbody, scope);
        return;
    case PY_NODE_IMPORT:
    case PY_NODE_IMPORT_FROM:
        collect_import(ctx, node, scope);
        return;
    case PY_NODE_GLOBAL:
    case PY_NODE_NONLOCAL:
        for (size_t i = 0; i < node->kids.len; ++i) {
            python_scope_declare_outer(ctx->scopes, scope, str_view(&node->kids.items[i]->name));
        }
        return;
    case PY_NODE_MATCH:
        expression_list(ctx, &node->kids, scope);
        for (size_t i = 0; i < node->body.len; ++i) {
            const PyNode *clause = node->body.items[i];
            expression_list(ctx, &clause->kids, scope);
            for (size_t j = 0; j < clause->targets.len; ++j) {
                const PyNode *target = clause->targets.items[j];
                bind_name(ctx, target, PY_BIND_MATCH_CAPTURE, target->start, scope);
            }
            collect_branch(ctx, &clause->body, scope);
        }
        return;
    case PY_NODE_TYPE_ALIAS:
        expression_list(ctx, &node->kids, scope);
        bind(ctx, str_view(&node->name), PY_BIND_TYPE_ALIAS, node->start, node->start.col, scope, node);
        return;
    case PY_NODE_DELETE:
        expression_list(ctx, &node->targets, scope);
        return;
    default:
        break;
    }
    expression_list(ctx, &node->kids, scope);
    expression_list(ctx, &node->targets, scope);
    expression_list(ctx, &node->decorators, scope);
    collect_suite(ctx, &node->body, scope);
    collect_suite(ctx, &node->orelse, scope);
    collect_suite(ctx, &node->finalbody, scope);
}

static void collect_suite(Collector *ctx, const PyNodeArray *body, int scope) {
    for (size_t i = 0; i < body->len; ++i) collect_statement(ctx, body->items[i], scope);
}

void python_collect_bindings(PythonLspSource source, const PyNode *module, PythonScopes *scopes,
                             PythonBindingTable *bindings, PythonAttributeUses *attributes,
                             bool *star_import, bool *dynamic_namespace) {
    Collector ctx = {
        .source = source, .scopes = scopes, .bindings = bindings,
        .attributes = attributes, .star_import = star_import, .dynamic_namespace = dynamic_namespace,
    };
    python_scope_push(scopes, PY_SCOPE_MODULE, -1, module, (PyPos){0, 0}, (PyPos){(int)source.count + 1, 0});
    collect_suite(&ctx, &module->body, 0);
    python_bindings_resolve(bindings, scopes);
    for (size_t i = 0; i < ctx.exported.len; ++i) {
        python_bindings_mark_export(bindings, scopes, str_view(&ctx.exported.items[i]));
    }
    strlist_free(&ctx.exported);
}
