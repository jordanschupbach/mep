#include "python_lsp_types.h"

#include "python_lsp_vocab.h"
#include "python_node_queries.h"

static int resolve(const PythonLspAnalysis *a, int scope, const PyNode *name) {
    return python_scope_resolve(&a->scopes, scope, str_view(&name->name), true);
}

static Str dotted(StrView head, StrView tail) {
    Str out = str_from(head);
    str_push(&out, '.');
    str_append(&out, tail);
    return out;
}

static Str module_type(StrView name) {
    Str type = str_from_cstr("module:");
    str_append(&type, name);
    return type;
}

static StrView name_type(const PythonLspAnalysis *analysis, const PyNode *expr, int scope) {
    int index = resolve(analysis, scope, expr);
    if (index < 0) return (StrView){0};
    const PythonBinding *binding = &analysis->bindings.bound.items[index];
    if (binding->type_name.len) return str_view(&binding->type_name);
    if (binding->kind == PY_BIND_CLASS) return str_view(&binding->name);
    if (binding->kind == PY_BIND_PARAM && binding->pos.line >= 0) {
        const PythonClass *cls = python_class_enclosing(&analysis->classes, &analysis->scopes, scope);
        const PyNode *owner = analysis->scopes.items[binding->scope].node;
        if (cls && owner && owner->params.len &&
            sv_eq(str_view(&owner->params.items[0]->name), str_view(&binding->name))) {
            return str_view(&cls->name);
        }
    }
    return (StrView){0};
}

Str python_lsp_receiver_type(const PythonLspAnalysis *analysis, const PyNode *expr, int scope) {
    if (!expr) return (Str){0};
    if (expr->kind == PY_NODE_NAME) {
        StrView inferred = name_type(analysis, expr, scope);
        StrView name = str_view(&expr->name);
        if (inferred.len) return str_from(inferred);
        if (python_lsp_type_members(name).len) return str_from(name);
        if (python_lsp_module_members(name).len) return module_type(name);
        return (Str){0};
    }
    if (expr->kind == PY_NODE_ATTRIBUTE) {
        Str owner = python_lsp_receiver_type(analysis, expr->kids.len ? expr->kids.items[0] : NULL, scope);
        Str result = STR_INIT;
        if (sv_starts_with(str_view(&owner), SV_LIT("module:"))) {
            Str submodule = dotted(sv_tail(str_view(&owner), 7), str_view(&expr->name));
            if (python_lsp_module_members(str_view(&submodule)).len) result = module_type(str_view(&submodule));
            str_free(&submodule);
        }
        str_free(&owner);
        return result;
    }
    return str_from(python_infer_type(&analysis->bindings, &analysis->scopes, expr, scope));
}

typedef ARRAY(const PyNode *) NodeStack;
typedef struct {
    const PythonLspAnalysis *analysis;
    const PyNode *module;
    PythonExternalReturnType external_return;
    const void *context;
    NodeStack parameters, functions;
} TypeContext;

static PythonType external_type(TypeContext *ctx, const PyNode *expr, int scope, int depth);
static PythonType binding_type(TypeContext *ctx, const PythonBinding *binding, int depth);
static Str qualified_name(TypeContext *ctx, const PyNode *expr, int scope, int depth);

void python_type_free(PythonType *type) {
    str_free(&type->qualified_name);
    for (size_t i = 0; i < type->elements.len; ++i) python_type_free(&type->elements.items[i]);
    array_free(&type->elements);
}

PythonType *python_type_append_element(PythonType *type) {
    return array_push_zeroed(&type->elements, 1);
}

static PythonType select_element(PythonType *type, size_t index) {
    PythonType selected = type->elements.items[index];
    type->elements.items[index] = (PythonType){0};
    python_type_free(type);
    return selected;
}

static Str take_name(PythonType type) {
    Str name = type.qualified_name;
    type.qualified_name = (Str){0};
    python_type_free(&type);
    return name;
}

static bool same_type(const PythonType *a, const PythonType *b) {
    if (!sv_eq(str_view(&a->qualified_name), str_view(&b->qualified_name)) || a->elements.len != b->elements.len) {
        return false;
    }
    for (size_t i = 0; i < a->elements.len; ++i) {
        if (!same_type(&a->elements.items[i], &b->elements.items[i])) return false;
    }
    return true;
}

static bool known_type(const PythonType *type) {
    if (type->qualified_name.len) return true;
    for (size_t i = 0; i < type->elements.len; ++i) {
        if (known_type(&type->elements.items[i])) return true;
    }
    return false;
}

static bool active(const NodeStack *stack, const PyNode *node) {
    for (size_t i = 0; i < stack->len; ++i) {
        if (stack->items[i] == node) return true;
    }
    return false;
}

static int value_binding(const PythonLspAnalysis *a, const PyNode *expr, int scope) {
    int latest = resolve(a, scope, expr);
    if (latest < 0) return -1;
    int owner = a->bindings.bound.items[latest].scope;
    const PythonBindingIndices *bindings = &a->scopes.items[owner].bindings;
    int found = -1;
    for (size_t i = 0; i < bindings->len; ++i) {
        int index = bindings->items[i];
        const PythonBinding *b = &a->bindings.bound.items[index];
        if (sv_eq(str_view(&b->name), str_view(&expr->name)) &&
            (b->pos.line < expr->start.line || (b->pos.line == expr->start.line && b->pos.col < expr->start.col))) {
            found = index;
        }
    }
    return found;
}

static Str imported_binding_name(const PythonBinding *binding) {
    if (binding->kind == PY_BIND_IMPORT) {
        bool alias = binding->node && binding->node->str_value.len;
        return str_from(str_view(alias ? &binding->import_module : &binding->name));
    }
    if (binding->kind == PY_BIND_IMPORT_FROM) {
        StrView module = str_view(&binding->import_module);
        if (module.len && module.ptr[0] != '.' && binding->import_symbol.len) {
            return dotted(module, str_view(&binding->import_symbol));
        }
    }
    return (Str){0};
}

typedef struct {
    const PyNode *param, *function;
    int position, depth;
    bool valid;
    Str agreed;
} ParameterCalls;

static void check_call(TypeContext *ctx, const PyNode *call, ParameterCalls *state) {
    if (!call->kids.len || call->kids.items[0]->kind != PY_NODE_NAME) return;
    int scope = python_scope_at(&ctx->analysis->scopes, call->start);
    int callee = resolve(ctx->analysis, scope, call->kids.items[0]);
    if (callee < 0 || ctx->analysis->bindings.bound.items[callee].node != state->function) return;
    const PyNode *argument = NULL;
    int seen = 0;
    for (size_t i = 1; i < call->kids.len; ++i) {
        const PyNode *child = call->kids.items[i];
        if (child->kind == PY_NODE_STARRED || (child->kind == PY_NODE_KEYWORD && !child->name.len)) {
            state->valid = false;
            return;
        }
        if (child->kind == PY_NODE_KEYWORD) {
            if (child->kids.len && sv_eq(str_view(&child->name), str_view(&state->param->name))) {
                argument = child->kids.items[0];
            }
        } else if (seen++ == state->position) {
            argument = child;
        }
    }
    if (!argument) return;
    Str name = take_name(external_type(ctx, argument, scope, state->depth + 1));
    if (!name.len || (state->agreed.len && !sv_eq(str_view(&name), str_view(&state->agreed)))) {
        state->valid = false;
    } else {
        str_set(&state->agreed, str_view(&name));
    }
    str_free(&name);
}

static void check_calls(TypeContext *ctx, const PyNode *node, ParameterCalls *state) {
    if (!node || !state->valid) return;
    if (node->kind == PY_NODE_CALL) check_call(ctx, node, state);
    const PyNodeArray *groups[] = {
        &node->kids, &node->targets, &node->body, &node->orelse, &node->finalbody,
        &node->handlers, &node->decorators, &node->params,
    };
    for (size_t i = 0; i < sizeof(groups) / sizeof(groups[0]); ++i) {
        const PyNodeArray *children = groups[i];
        for (size_t j = 0; j < children->len; ++j) check_calls(ctx, children->items[j], state);
    }
}

static PythonType parameter_type(TypeContext *ctx, const PythonBinding *binding, int depth) {
    const PyNode *param = binding->node;
    if (!param || param->kind != PY_NODE_PARAM || param->str_value.len ||
        (param->kids.len && param->kids.items[0]->kind != PY_NODE_PLACEHOLDER)) return (PythonType){0};
    const PythonScope *scope = &ctx->analysis->scopes.items[binding->scope];
    const PyNode *fn = scope->node;
    if (!fn || fn->kind != PY_NODE_FUNCTION_DEF || scope->parent < 0 ||
        ctx->analysis->scopes.items[scope->parent].kind == PY_SCOPE_CLASS ||
        active(&ctx->parameters, param)) return (PythonType){0};

    ParameterCalls state = {.param = param, .function = fn, .position = -1, .depth = depth, .valid = true};
    int position = 0;
    for (size_t i = 0; i < fn->params.len; ++i) {
        const PyNode *p = fn->params.items[i];
        if (sv_eq_cstr(str_view(&p->str_value), "/")) continue;
        if (p->str_value.len) break;
        if (p == param) state.position = position;
        ++position;
    }
    array_push(&ctx->parameters, param);
    check_calls(ctx, ctx->module, &state);
    --ctx->parameters.len;
    if (!state.valid) str_free(&state.agreed);
    return (PythonType){.qualified_name = state.agreed};
}

static bool collect_returns(const PyNode *node, NodeStack *returns) {
    if (!node) return true;
    switch (node->kind) {
    case PY_NODE_YIELD:
    case PY_NODE_YIELD_FROM: return false;
    case PY_NODE_FUNCTION_DEF:
    case PY_NODE_CLASS_DEF:
    case PY_NODE_LAMBDA: return true;
    case PY_NODE_RETURN: array_push(returns, node); break;
    default: break;
    }
    const PyNodeArray *groups[] = {
        &node->kids, &node->targets, &node->body, &node->orelse, &node->finalbody, &node->handlers,
    };
    for (size_t i = 0; i < sizeof(groups) / sizeof(groups[0]); ++i) {
        const PyNodeArray *children = groups[i];
        for (size_t j = 0; j < children->len; ++j) {
            if (!collect_returns(children->items[j], returns)) return false;
        }
    }
    return true;
}

static bool always_returns(const PyNodeArray *suite) {
    if (!suite->len) return false;
    const PyNode *last = suite->items[suite->len - 1];
    if (last->kind == PY_NODE_RETURN || last->kind == PY_NODE_RAISE) return true;
    return last->kind == PY_NODE_IF && always_returns(&last->body) && always_returns(&last->orelse);
}

static PythonType local_return_type(TypeContext *ctx, const PyNode *fn, int depth) {
    if (!fn || fn->kind != PY_NODE_FUNCTION_DEF || fn->is_async || fn->kids.len ||
        !always_returns(&fn->body) || active(&ctx->functions, fn)) return (PythonType){0};
    int inner = -1;
    for (size_t i = 0; i < ctx->analysis->scopes.len; ++i) {
        const PythonScope *scope = &ctx->analysis->scopes.items[i];
        if (scope->node == fn && scope->kind == PY_SCOPE_FUNCTION) inner = (int)i;
    }
    if (inner < 0) return (PythonType){0};

    NodeStack returns = {0};
    bool valid = true;
    for (size_t i = 0; i < fn->body.len && valid; ++i) valid = collect_returns(fn->body.items[i], &returns);
    PythonType agreed = {0};
    array_push(&ctx->functions, fn);
    for (size_t i = 0; i < returns.len && valid; ++i) {
        const PyNode *stmt = returns.items[i];
        if (!stmt->kids.len) {
            valid = false;
            break;
        }
        PythonType type = external_type(ctx, stmt->kids.items[0], inner, depth + 1);
        if (!known_type(&type) || (i && !same_type(&type, &agreed))) valid = false;
        python_type_free(&agreed);
        agreed = type;
    }
    --ctx->functions.len;
    array_free(&returns);
    if (!valid) python_type_free(&agreed);
    return agreed;
}

static PythonType element_type(TypeContext *ctx, const PyNode *expr, int scope, int depth) {
    if (!expr || depth > 32) return (PythonType){0};
    if (expr->kind == PY_NODE_CALL && expr->kids.len && expr->kids.items[0]->kind == PY_NODE_NAME &&
        resolve(ctx->analysis, scope, expr->kids.items[0]) < 0) {
        StrView name = str_view(&expr->kids.items[0]->name);
        bool enumerate = sv_eq_cstr(name, "enumerate");
        if (enumerate || sv_eq_cstr(name, "zip")) {
            PythonType step = {0};
            if (enumerate) python_type_append_element(&step);
            for (size_t i = 1; i < expr->kids.len; ++i) {
                const PyNode *arg = expr->kids.items[i];
                if (arg->kind == PY_NODE_KEYWORD) continue;
                if (arg->kind == PY_NODE_STARRED) {
                    python_type_free(&step);
                    return step;
                }
                PythonType type = element_type(ctx, arg, scope, depth + 1);
                array_push(&step.elements, type);
                if (enumerate) break;
            }
            return step;
        }
    }
    PythonType whole = external_type(ctx, expr, scope, depth + 1);
    if (!whole.elements.len) {
        python_type_free(&whole);
        return whole;
    }
    for (size_t i = 1; i < whole.elements.len; ++i) {
        if (!same_type(&whole.elements.items[0], &whole.elements.items[i])) {
            python_type_free(&whole);
            return whole;
        }
    }
    return select_element(&whole, 0);
}

static PythonType binding_type(TypeContext *ctx, const PythonBinding *binding, int depth) {
    if (binding->kind == PY_BIND_PARAM) return parameter_type(ctx, binding, depth);
    PythonType type = binding->kind == PY_BIND_FOR_TARGET
                         ? element_type(ctx, binding->iterable, binding->scope, depth + 1)
                         : external_type(ctx, binding->value, binding->scope, depth + 1);
    for (size_t i = 0; i < binding->value_path.len; ++i) {
        PythonUnpackStep step = binding->value_path.items[i];
        if (type.elements.len != step.count || step.index >= step.count) {
            python_type_free(&type);
            return type;
        }
        type = select_element(&type, step.index);
    }
    return type;
}

static bool constant_is(const PyNode *node, const char *name) {
    return node && node->kind == PY_NODE_CONSTANT && sv_eq_cstr(str_view(&node->name), name);
}

static PythonType subplots_type(const PyNode *call) {
    PythonType type = {0};
    python_type_append_element(&type)->qualified_name = str_from_cstr("matplotlib.figure.Figure");
    PythonType *axes = python_type_append_element(&type);
    const PyNode *rows = NULL, *cols = NULL, *squeeze = NULL;
    size_t positional = 0;
    for (size_t i = 1; i < call->kids.len; ++i) {
        const PyNode *arg = call->kids.items[i];
        if (arg->kind == PY_NODE_STARRED || (arg->kind == PY_NODE_KEYWORD && !arg->name.len)) return type;
        if (arg->kind == PY_NODE_KEYWORD) {
            if (!arg->kids.len) continue;
            StrView name = str_view(&arg->name);
            if (sv_eq_cstr(name, "nrows")) rows = arg->kids.items[0];
            if (sv_eq_cstr(name, "ncols")) cols = arg->kids.items[0];
            if (sv_eq_cstr(name, "squeeze")) squeeze = arg->kids.items[0];
        } else {
            if (!positional) rows = arg;
            if (positional == 1) cols = arg;
            ++positional;
        }
    }
    if (constant_is(squeeze, "False")) {
        axes->qualified_name = str_from_cstr("numpy.ndarray");
    } else if ((!squeeze || constant_is(squeeze, "True")) && (!rows || rows->kind == PY_NODE_NUMBER) &&
               (!cols || cols->kind == PY_NODE_NUMBER)) {
        bool single = (!rows || sv_eq_cstr(str_view(&rows->name), "1")) &&
                      (!cols || sv_eq_cstr(str_view(&cols->name), "1"));
        axes->qualified_name = str_from_cstr(single ? "matplotlib.axes.Axes" : "numpy.ndarray");
    }
    return type;
}

static PythonType external_type(TypeContext *ctx, const PyNode *expr, int scope, int depth) {
    if (!expr || depth > 32) return (PythonType){0};
    if (expr->kind == PY_NODE_NAME) {
        int index = value_binding(ctx->analysis, expr, scope);
        if (index >= 0) return binding_type(ctx, &ctx->analysis->bindings.bound.items[index], depth);
    } else if (expr->kind == PY_NODE_TUPLE || expr->kind == PY_NODE_LIST) {
        PythonType type = {0};
        for (size_t i = 0; i < expr->kids.len; ++i) {
            const PyNode *item = expr->kids.items[i];
            if (item->kind == PY_NODE_STARRED) {
                python_type_free(&type);
                break;
            }
            PythonType element = external_type(ctx, item, scope, depth + 1);
            array_push(&type.elements, element);
        }
        return type;
    } else if (expr->kind == PY_NODE_CALL && expr->kids.len) {
        const PyNode *callee = expr->kids.items[0];
        if (callee->kind == PY_NODE_NAME) {
            int index = resolve(ctx->analysis, scope, callee);
            if (index >= 0) {
                const PythonBinding *binding = &ctx->analysis->bindings.bound.items[index];
                if (binding->kind == PY_BIND_FUNCTION) return local_return_type(ctx, binding->node, depth);
            }
        }
        Str name = qualified_name(ctx, callee, scope, depth + 1);
        PythonType type = {0};
        if (sv_eq_cstr(str_view(&name), "matplotlib.pyplot.subplots")) type = subplots_type(expr);
        else if (name.len && ctx->external_return) type = ctx->external_return(ctx->context, str_view(&name));
        str_free(&name);
        return type;
    } else if (expr->kind == PY_NODE_SUBSCRIPT && expr->kids.len == 2 &&
               expr->kids.items[1]->kind == PY_NODE_NUMBER) {
        PythonType owner = external_type(ctx, expr->kids.items[0], scope, depth + 1);
        StrView index = str_view(&expr->kids.items[1]->name);
        for (size_t i = 0; i < owner.elements.len; ++i) {
            Str decimal = str_printf("%zu", i);
            bool match = sv_eq(str_view(&decimal), index);
            str_free(&decimal);
            if (match) return select_element(&owner, i);
        }
        python_type_free(&owner);
    }
    return (PythonType){0};
}

static Str qualified_name(TypeContext *ctx, const PyNode *expr, int scope, int depth) {
    if (!expr || depth > 32) return (Str){0};
    if (expr->kind == PY_NODE_NAME) {
        int index = value_binding(ctx->analysis, expr, scope);
        if (index < 0) return (Str){0};
        const PythonBinding *binding = &ctx->analysis->bindings.bound.items[index];
        Str imported = imported_binding_name(binding);
        if (imported.len) return imported;
        str_free(&imported);
        if (!binding->value_path.len && binding->kind != PY_BIND_PARAM && binding->kind != PY_BIND_FOR_TARGET) {
            return qualified_name(ctx, binding->value, binding->scope, depth + 1);
        }
        return take_name(binding_type(ctx, binding, depth + 1));
    }
    if (expr->kind == PY_NODE_ATTRIBUTE && expr->kids.len) {
        Str owner = qualified_name(ctx, expr->kids.items[0], scope, depth + 1);
        if (owner.len) {
            str_push(&owner, '.');
            str_append(&owner, str_view(&expr->name));
        }
        return owner;
    }
    return take_name(external_type(ctx, expr, scope, depth + 1));
}

Str python_lsp_qualified_name(const PythonLspAnalysis *analysis, const PyNode *module, const PyNode *expr,
                              int scope, PythonExternalReturnType external_return, const void *context) {
    TypeContext ctx = {.analysis = analysis, .module = module, .external_return = external_return, .context = context};
    Str name = qualified_name(&ctx, expr, scope, 0);
    array_free(&ctx.parameters);
    array_free(&ctx.functions);
    return name;
}

Str python_lsp_qualified_name_at(const PythonLspAnalysis *analysis, const PythonParseResult *parse,
                                 PythonPosition pos, PythonExternalReturnType external_return, const void *context) {
    if (python_cursor_in_text(parse->module, &parse->lex, pos)) return (Str){0};
    PythonNameHit hit = python_node_name_at(parse->module, (PyPos){pos.line, pos.col});
    if (!hit.found) return (Str){0};
    int scope = python_scope_at(&analysis->scopes, (PyPos){hit.pos.line, hit.pos.col});
    TypeContext ctx = {.analysis = analysis, .module = parse->module, .external_return = external_return,
                       .context = context};
    Str name = {0};
    if (hit.is_attribute) {
        name = qualified_name(&ctx, hit.owner, scope, 0);
        if (name.len) {
            str_push(&name, '.');
            str_append(&name, hit.name);
        }
    } else {
        int index = python_scope_resolve(&analysis->scopes, scope, hit.name, true);
        if (index >= 0) {
            const PythonBinding *binding = &analysis->bindings.bound.items[index];
            name = imported_binding_name(binding);
            if (!name.len) {
                str_free(&name);
                name = binding->value_path.len ? take_name(binding_type(&ctx, binding, 0))
                                               : qualified_name(&ctx, binding->value, binding->scope, 0);
            }
        }
    }
    array_free(&ctx.parameters);
    array_free(&ctx.functions);
    return name;
}
