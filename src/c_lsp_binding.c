#include "c_lsp_binding.h"

#include "c_lsp_symbols.h"

void c_lsp_binding_make(CLspBinding *out, const CNode *node, CLspBindingKind kind, unsigned flags, StrView path) {
    CLspBinding binding = {
        .name = str_view(&node->name), .kind = kind, .pos = node->name_pos,
        .name_end_col = node->name_end_col, .flags = flags, .node = node,
        .path = str_from(path),
    };
    if (kind != C_LSP_BIND_ENUM_CONSTANT) {
        binding.type = &node->type;
        binding.detail = kind == C_LSP_BIND_PARAMETER ? c_lsp_describe_parameter(node) :
                                                       c_lsp_describe_declaration(node);
    }
    *out = binding;
}

void c_lsp_binding_enumerator(CLspBinding *out, const CNode *tag, const CNode *node, StrView path) {
    CLspBinding binding;
    c_lsp_binding_make(&binding, node, C_LSP_BIND_ENUM_CONSTANT, 0, path);
    binding.used = path.len != 0;
    binding.detail = str_from_cstr("enumeration constant of ");
    if (tag->name.len) {
        str_append_cstr(&binding.detail, "enum ");
        str_append(&binding.detail, str_view(&tag->name));
    } else {
        str_append_cstr(&binding.detail, "an anonymous enum");
    }
    *out = binding;
}

void c_lsp_binding_define(CLspBinding *binding, const CNode *node, unsigned flags) {
    binding->is_definition = true;
    binding->pos = node->name_pos;
    binding->name_end_col = node->name_end_col;
    binding->node = node;
    binding->flags |= flags;
    str_free(&binding->detail);
    binding->detail = c_lsp_describe_declaration(node);
}

size_t c_lsp_binding_append(CLspBindings *bindings, CLspBinding binding) {
    array_push(bindings, binding);
    return bindings->len - 1;
}

size_t c_lsp_binding_declare(CLspBindings *bindings, CLspScopes *scopes, CLspBinding binding) {
    binding.scope = (int)scopes->stack.len - 1;
    size_t index = c_lsp_binding_append(bindings, binding);
    c_lsp_scope_bind(scopes, binding.name, index);
    return index;
}

void c_lsp_bindings_clear(CLspBindings *bindings) {
    for (size_t i = 0; i < bindings->len; ++i) {
        str_free(&bindings->items[i].detail);
        str_free(&bindings->items[i].path);
    }
    bindings->len = 0;
}

void c_lsp_bindings_free(CLspBindings *bindings) {
    c_lsp_bindings_clear(bindings);
    array_free(bindings);
}

void c_lsp_visit_file_bindings(const CNode *unit, void *context, CLspVisitFileBinding visit,
                               CLspVisitLocalDeclaration visit_declaration) {
    for (size_t i = 0; i < unit->body.len; ++i) {
        const CNode *node = unit->body.items[i];
        if (node->kind == C_AST_NODE_FunctionDef && node->name.len) {
            visit(context, node, C_LSP_BIND_FUNCTION, node->flags, true);
        } else if (node->kind == C_AST_NODE_Declaration) {
            visit_declaration(context, node);
            for (size_t j = 0; j < node->kids.len; ++j) {
                const CNode *entry = node->kids.items[j];
                if (entry->kind != C_AST_NODE_Declarator || !entry->name.len) continue;
                if (node->flags & C_AST_FLAG_Typedef) {
                    visit(context, entry, C_LSP_BIND_TYPEDEF, node->flags, true);
                } else {
                    const bool function = entry->type.fields.is_function;
                    // Only the initializer makes a file-scope declaration a definition here.
                    const bool definition = !(node->flags & C_AST_FLAG_Extern) && !function && entry->kids.len;
                    visit(context, entry, function ? C_LSP_BIND_FUNCTION : C_LSP_BIND_VARIABLE,
                          node->flags | entry->flags, definition);
                }
            }
        }
    }
}

typedef struct Target {
    StrView name;
    bool global, local, parameter;
    const CNode *node;
} Target;

static void match_global(void *context, const CNode *node, CLspBindingKind kind,
                         unsigned flags, bool definition) {
    (void)kind;
    (void)flags;
    Target *target = context;
    if (!sv_eq(str_view(&node->name), target->name) || (target->global && !definition)) return;
    target->global = true;
    target->node = node;
}

static void match_enumerators(Target *target, const CNode *declaration, bool local) {
    if (target->global) return;
    for (size_t i = 0; i < declaration->kids.len; ++i) {
        const CNode *tag = declaration->kids.items[i];
        if (tag->kind != C_AST_NODE_EnumDecl) continue;
        for (size_t j = 0; j < tag->body.len; ++j) {
            const CNode *entry = tag->body.items[j];
            if (entry->kind != C_AST_NODE_Enumerator || !sv_eq(str_view(&entry->name), target->name)) continue;
            target->global = !local;
            target->local = local;
            target->parameter = false;
            target->node = entry;
            return;
        }
    }
}

static void match_global_tags(void *context, const CNode *declaration) {
    match_enumerators(context, declaration, false);
}

static void match_local(void *context, const CNode *declaration, const CNode *node) {
    Target *target = context;
    if (sv_eq(str_view(&node->name), target->name)) {
        target->local = true;
        target->parameter = declaration == NULL;
        target->node = node;
    }
}

static void match_local_tags(void *context, const CNode *declaration) {
    match_enumerators(context, declaration, true);
}

CLspBindingTarget c_lsp_binding_target(const CNode *unit, const CNode *function, CPos cursor, StrView name) {
    Target target = {.name = name};
    c_lsp_visit_file_bindings(unit, &target, match_global, match_global_tags);
    c_lsp_visit_locals(function, cursor, &target, match_local, match_local_tags);
    return (CLspBindingTarget){target.node, target.local, target.parameter};
}
