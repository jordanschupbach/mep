#include "python_lsp_bindings.h"
#include "python_lsp_vocab.h"

int python_binding_add(PythonBindingTable *table, PythonScopes *scopes, StrView name,
                       PythonBindKind kind, PyPos pos, int end_col, int scope, const PyNode *node,
                       bool conditional) {
    if (!name.len) return -1;
    int target = python_scope_binding_owner(scopes, scope, name);
    int index = (int)table->bound.len;
    PythonBinding value = {
        .name = str_from(name), .kind = kind, .pos = pos, .end_col = end_col,
        .scope = target, .node = node, .conditional = conditional,
    };
    array_push(&table->bound, value);
    python_scope_record_binding(scopes, target, name, index);
    return index;
}

void python_use_add(PythonBindingTable *table, StrView name, PyPos pos, int end_col, int scope, bool soft) {
    PythonUse use = {
        .name = str_from(name), .pos = pos, .end_col = end_col, .scope = scope, .binding = -1, .soft = soft,
    };
    array_push(&table->reads, use);
}

void python_bindings_resolve(PythonBindingTable *table, const PythonScopes *scopes) {
    for (size_t i = 0; i < table->reads.len; ++i) {
        PythonUse *use = &table->reads.items[i];
        StrView name = str_view(&use->name);
        int index = python_scope_resolve(scopes, use->scope, name, true);
        use->binding = index;
        if (index < 0) continue;
        // A read can refer to any of the assignments in this scope, such as
        // definitions in the two branches of an if statement.
        int owner = table->bound.items[index].scope;
        const PythonBindingIndices *bindings = &scopes->items[owner].bindings;
        for (size_t j = 0; j < bindings->len; ++j) {
            PythonBinding *binding = &table->bound.items[bindings->items[j]];
            if (sv_eq(str_view(&binding->name), name)) binding->used = true;
        }
    }
}

void python_bindings_mark_export(PythonBindingTable *table, const PythonScopes *scopes, StrView name) {
    int index = python_scope_resolve(scopes, 0, name, true);
    if (index >= 0) table->bound.items[index].used = true;
}

void python_binding_table_free(PythonBindingTable *table) {
    for (size_t i = 0; i < table->bound.len; ++i) {
        PythonBinding *binding = &table->bound.items[i];
        str_free(&binding->name);
        str_free(&binding->detail);
        str_free(&binding->doc);
        str_free(&binding->type_name);
        str_free(&binding->import_module);
        str_free(&binding->import_symbol);
        array_free(&binding->value_path);
    }
    for (size_t i = 0; i < table->reads.len; ++i) str_free(&table->reads.items[i].name);
    array_free(&table->bound);
    array_free(&table->reads);
}

StrView python_annotation_type(const PyNode *node) {
    if (!node) return (StrView){0};
    if (node->kind == PY_NODE_NAME) return str_view(&node->name);
    if (node->kind == PY_NODE_STR) return str_view(&node->str_value);
    if (node->kind == PY_NODE_SUBSCRIPT && node->kids.len && node->kids.items[0]->kind == PY_NODE_NAME) {
        return str_view(&node->kids.items[0]->name);
    }
    return (StrView){0};
}

StrView python_infer_type(const PythonBindingTable *table, const PythonScopes *scopes, const PyNode *node, int scope) {
    if (!node) return (StrView){0};
    switch (node->kind) {
    case PY_NODE_STR:
    case PY_NODE_F_STRING: return SV_LIT("str");
    case PY_NODE_LIST:
    case PY_NODE_LIST_COMP: return SV_LIT("list");
    case PY_NODE_DICT:
    case PY_NODE_DICT_COMP: return SV_LIT("dict");
    case PY_NODE_SET:
    case PY_NODE_SET_COMP: return SV_LIT("set");
    case PY_NODE_TUPLE: return SV_LIT("tuple");
    case PY_NODE_NUMBER: {
        StrView literal = str_view(&node->name);
        if (sv_ends_with(literal, SV_LIT("j")) || sv_ends_with(literal, SV_LIT("J"))) return SV_LIT("complex");
        return sv_find_any(literal, ".eE", 0) != SV_NPOS ? SV_LIT("float") : SV_LIT("int");
    }
    case PY_NODE_CONSTANT: {
        StrView name = str_view(&node->name);
        if (sv_eq_cstr(name, "True") || sv_eq_cstr(name, "False")) return SV_LIT("bool");
        break;
    }
    case PY_NODE_NAME: {
        int index = python_scope_resolve(scopes, scope, str_view(&node->name), true);
        if (index >= 0) {
            StrView type = str_view(&table->bound.items[index].type_name);
            if (sv_starts_with(type, SV_LIT("module:"))) return type;
        }
        break;
    }
    case PY_NODE_CALL: {
        if (!node->kids.len || node->kids.items[0]->kind != PY_NODE_NAME) break;
        StrView name = str_view(&node->kids.items[0]->name);
        if (python_lsp_type_members(name).len) return name;
        int index = python_scope_resolve(scopes, scope, name, true);
        if (index >= 0 && table->bound.items[index].kind == PY_BIND_CLASS) return name;
        break;
    }
    default: break;
    }
    return (StrView){0};
}

typedef struct {
    PythonBindingTable *table;
    PythonScopes *scopes;
    PythonCollectTargetUse collect_use;
    void *context;
    int scope;
    PythonBindKind kind;
    bool conditional;
    PythonUnpackPath path;
} TargetWalker;

static bool starred_target(const PyNode *target) {
    if (target->kind == PY_NODE_STARRED) return true;
    for (size_t i = 0; i < target->kids.len; ++i) {
        if (target->kids.items[i]->kind == PY_NODE_STARRED) return true;
    }
    return false;
}

static void walk_target(TargetWalker *walker, const PyNode *target, const PyNode *value) {
    if (!target) return;
    switch (target->kind) {
    case PY_NODE_NAME: {
        StrView name = str_view(&target->name);
        int index = python_binding_add(walker->table, walker->scopes, name, walker->kind, target->start,
                                       target->start.col + (int)name.len, walker->scope, target, walker->conditional);
        if (index < 0 || !value) return;
        PythonBinding *binding = &walker->table->bound.items[index];
        for (size_t i = 0; i < walker->path.len; ++i) array_push(&binding->value_path, walker->path.items[i]);
        if (walker->kind == PY_BIND_FOR_TARGET) {
            binding->iterable = value;
        } else {
            binding->value = value;
            if (!walker->path.len) {
                str_set(&binding->type_name, python_infer_type(walker->table, walker->scopes, value, walker->scope));
            }
        }
        return;
    }
    case PY_NODE_TUPLE:
    case PY_NODE_LIST:
    case PY_NODE_STARRED: {
        size_t before = walker->table->bound.len;
        const PyNode *source = starred_target(target) ? NULL : value;
        for (size_t i = 0; i < target->kids.len; ++i) {
            array_push(&walker->path, ((PythonUnpackStep){i, target->kids.len}));
            walk_target(walker, target->kids.items[i], source);
            --walker->path.len;
        }
        for (size_t i = before; i < walker->table->bound.len; ++i) walker->table->bound.items[i].unpacked = true;
        return;
    }
    default:
        // Assigning to an attribute or index reads the receiver.
        if (walker->collect_use) walker->collect_use(walker->context, target, walker->scope);
        return;
    }
}

void python_bind_target(PythonBindingTable *table, PythonScopes *scopes, const PyNode *target,
                        int scope, PythonBindKind kind, const PyNode *value, bool conditional,
                        PythonCollectTargetUse collect_use, void *context) {
    TargetWalker walker = {
        .table = table, .scopes = scopes, .collect_use = collect_use, .context = context,
        .scope = scope, .kind = kind, .conditional = conditional,
    };
    walk_target(&walker, target, value);
    array_free(&walker.path);
}
