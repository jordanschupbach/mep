#include "python_lsp_classes.h"

enum { MEMBER_METHOD = 6, MEMBER_PROPERTY = 7, MEMBER_FIELD = 8 };

typedef struct {
    PythonLspSource source;
    const PythonScopes *scopes;
    const PythonBindingTable *bindings;
} ClassContext;

static bool known_member(const PythonClassMembers *members, StrView name) {
    for (size_t i = 0; i < members->len; ++i) {
        if (sv_eq(str_view(&members->items[i].name), name)) return true;
    }
    return false;
}

static Str field_detail(const ClassContext *ctx, const PythonClass *info, const PyNode *stmt) {
    if (!stmt->kids.len) return (Str){0};
    const PyNode *value = stmt->kids.items[0];
    if (stmt->kind == PY_NODE_ANN_ASSIGN) return python_lsp_node_text(ctx->source, value);
    if (stmt->kind == PY_NODE_ASSIGN) {
        int scope = info->scope < 0 ? 0 : info->scope;
        return str_from(python_infer_type(ctx->bindings, ctx->scopes, value, scope));
    }
    return (Str){0};
}

static void add_field(const ClassContext *ctx, PythonClass *info, const PyNode *stmt,
                      const PyNode *target, PyPos pos) {
    PythonClassMember field = {
        .name = str_from(str_view(&target->name)), .detail = field_detail(ctx, info, stmt),
        .pos = pos, .kind = MEMBER_FIELD,
    };
    array_push(&info->members, field);
}

static void gather_self_fields(const ClassContext *ctx, const PyNodeArray *body, StrView self_name,
                               PythonClass *info) {
    for (size_t i = 0; i < body->len; ++i) {
        const PyNode *stmt = body->items[i];
        if (stmt->kind == PY_NODE_ASSIGN || stmt->kind == PY_NODE_ANN_ASSIGN || stmt->kind == PY_NODE_AUG_ASSIGN) {
            for (size_t j = 0; j < stmt->targets.len; ++j) {
                const PyNode *target = stmt->targets.items[j];
                if (target->kind != PY_NODE_ATTRIBUTE || !target->kids.len) continue;
                const PyNode *owner = target->kids.items[0];
                if (owner->kind != PY_NODE_NAME || !sv_eq(str_view(&owner->name), self_name)) continue;
                if (!known_member(&info->members, str_view(&target->name))) {
                    add_field(ctx, info, stmt, target, target->name_pos);
                }
            }
        }
        gather_self_fields(ctx, &stmt->body, self_name, info);
        gather_self_fields(ctx, &stmt->orelse, self_name, info);
        gather_self_fields(ctx, &stmt->finalbody, self_name, info);
        for (size_t j = 0; j < stmt->handlers.len; ++j) {
            gather_self_fields(ctx, &stmt->handlers.items[j]->body, self_name, info);
        }
    }
}

static int method_kind(PythonLspSource source, const PyNodeArray *decorators) {
    for (size_t i = 0; i < decorators->len; ++i) {
        Str text = python_lsp_decorator_text(source, decorators->items[i]);
        StrView name = str_view(&text);
        bool property = sv_eq_cstr(name, "property") || sv_find(name, SV_LIT(".setter"), 0) != SV_NPOS;
        str_free(&text);
        if (property) return MEMBER_PROPERTY;
    }
    return MEMBER_METHOD;
}

static void gather_members(const ClassContext *ctx, const PyNode *cls, PythonClass *info) {
    for (size_t i = 0; i < cls->body.len; ++i) {
        const PyNode *stmt = cls->body.items[i];
        if (stmt->kind == PY_NODE_FUNCTION_DEF) {
            PythonClassMember method = {
                .name = str_from(str_view(&stmt->name)), .detail = python_lsp_function_signature(ctx->source, stmt),
                .doc = str_from(python_lsp_docstring(stmt)), .pos = stmt->name_pos,
                .kind = method_kind(ctx->source, &stmt->decorators),
            };
            array_push(&info->members, method);
            StrView self = stmt->params.len ? str_view(&stmt->params.items[0]->name) : SV_LIT("self");
            if (self.len) gather_self_fields(ctx, &stmt->body, self, info);
        } else if (stmt->kind == PY_NODE_ASSIGN || stmt->kind == PY_NODE_ANN_ASSIGN) {
            for (size_t j = 0; j < stmt->targets.len; ++j) {
                const PyNode *target = stmt->targets.items[j];
                if (target->kind == PY_NODE_NAME) add_field(ctx, info, stmt, target, target->start);
            }
        }
    }
}

static int class_scope(const PythonScopes *scopes, const PyNode *node) {
    for (size_t i = 0; i < scopes->len; ++i) {
        if (scopes->items[i].node == node) return (int)i;
    }
    return -1;
}

static void gather_classes(const ClassContext *ctx, const PyNodeArray *body, StrView prefix, PythonClasses *classes) {
    for (size_t i = 0; i < body->len; ++i) {
        const PyNode *stmt = body->items[i];
        if (stmt->kind == PY_NODE_CLASS_DEF) {
            PythonClass info = {.node = stmt, .scope = class_scope(ctx->scopes, stmt)};
            if (prefix.len) {
                str_append(&info.name, prefix);
                str_push(&info.name, '.');
            }
            str_append(&info.name, str_view(&stmt->name));
            for (size_t j = 0; j < stmt->kids.len; ++j) {
                const PyNode *base = stmt->kids.items[j];
                if (base->kind != PY_NODE_KEYWORD) {
                    Str text = python_lsp_node_text(ctx->source, base);
                    array_push(&info.bases, text);
                }
            }
            gather_members(ctx, stmt, &info);
            array_push(classes, info);
            gather_classes(ctx, &stmt->body, str_view(&info.name), classes);
        } else {
            gather_classes(ctx, &stmt->body, prefix, classes);
            gather_classes(ctx, &stmt->orelse, prefix, classes);
            gather_classes(ctx, &stmt->finalbody, prefix, classes);
            for (size_t j = 0; j < stmt->handlers.len; ++j) {
                gather_classes(ctx, &stmt->handlers.items[j]->body, prefix, classes);
            }
        }
    }
}

PythonClasses python_lsp_classes(PythonLspSource source, const PythonScopes *scopes,
                                 const PythonBindingTable *bindings, const PyNode *module) {
    ClassContext ctx = {source, scopes, bindings};
    PythonClasses classes = {0};
    gather_classes(&ctx, &module->body, (StrView){0}, &classes);
    return classes;
}

void python_lsp_classes_free(PythonClasses *classes) {
    for (size_t i = 0; i < classes->len; ++i) {
        PythonClass *info = &classes->items[i];
        for (size_t j = 0; j < info->members.len; ++j) {
            PythonClassMember *member = &info->members.items[j];
            str_free(&member->name);
            str_free(&member->detail);
            str_free(&member->doc);
        }
        array_free(&info->members);
        strlist_free(&info->bases);
        str_free(&info->name);
    }
    array_free(classes);
}

const PythonClass *python_class_named(const PythonClasses *classes, StrView name) {
    for (size_t i = 0; i < classes->len; ++i) {
        if (sv_eq(str_view(&classes->items[i].name), name)) return &classes->items[i];
    }
    return NULL;
}

const PythonClass *python_class_enclosing(const PythonClasses *classes, const PythonScopes *scopes, int index) {
    while (index >= 0) {
        for (size_t i = 0; i < classes->len; ++i) {
            if (classes->items[i].scope == index) return &classes->items[i];
        }
        index = scopes->items[index].parent;
    }
    return NULL;
}

static void gather_inherited(const PythonClasses *classes, const PythonClass *info, int depth,
                             PythonInheritedMembers *members) {
    if (!info || depth > 8) return;
    for (size_t i = 0; i < info->members.len; ++i) {
        const PythonClassMember *candidate = &info->members.items[i];
        bool seen = false;
        for (size_t j = 0; j < members->len; ++j) {
            if (sv_eq(str_view(&candidate->name), str_view(&members->items[j]->name))) {
                seen = true;
                break;
            }
        }
        if (!seen) array_push(members, candidate);
    }
    for (size_t i = 0; i < info->bases.len; ++i) {
        const PythonClass *base = python_class_named(classes, str_view(&info->bases.items[i]));
        if (base != info) gather_inherited(classes, base, depth + 1, members);
    }
}

PythonInheritedMembers python_class_members(const PythonClasses *classes, const PythonClass *info) {
    PythonInheritedMembers members = {0};
    gather_inherited(classes, info, 0, &members);
    return members;
}

void python_inherited_members_free(PythonInheritedMembers *members) { array_free(members); }
