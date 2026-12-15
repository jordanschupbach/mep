#include "ocaml_lsp_target.h"
#include "base/fs.h"
#include "ocaml_lsp_odoc.h"

#include <ctype.h>
#include <string.h>

static bool node_is(TSNode node, const char *type) {
    return !ts_node_is_null(node) && !strcmp(ts_node_type(node), type);
}

static OcamlTargetKind classify(TSNode node) {
    if (ts_node_is_null(node)) return OCAML_TARGET_NONE;
    const char *type = ts_node_type(node);
    static const struct { const char *type; OcamlTargetKind kind; } identifiers[] = {
        {"value_name", OCAML_TARGET_VALUE}, {"value_pattern", OCAML_TARGET_VALUE},
        {"module_name", OCAML_TARGET_MODULE}, {"module_type_name", OCAML_TARGET_MODULE_TYPE},
        {"type_constructor", OCAML_TARGET_TYPE}, {"constructor_name", OCAML_TARGET_CONSTRUCTOR},
        {"field_name", OCAML_TARGET_FIELD}, {"class_name", OCAML_TARGET_CLASS},
        {"method_name", OCAML_TARGET_METHOD}, {"label_name", OCAML_TARGET_LABEL},
    };
    for (size_t i = 0; i < sizeof identifiers / sizeof *identifiers; ++i)
        if (!strcmp(type, identifiers[i].type)) return identifiers[i].kind;
    return OCAML_TARGET_NONE;
}

static TSNode identifier_at(TSNode root, uint32_t cursor, OcamlTargetKind *kind) {
    for (uint32_t back = 0; back <= 1 && back <= cursor; ++back) {
        const uint32_t byte = cursor - back;
        const TSNode node = ts_node_named_descendant_for_byte_range(root, byte, byte);
        const OcamlTargetKind candidate = classify(node);
        if (candidate != OCAML_TARGET_NONE && ts_node_start_byte(node) <= byte && byte <= ts_node_end_byte(node)) {
            *kind = candidate;
            return node;
        }
    }
    return (TSNode){0};
}

static StrList path_up_to(TSNode node, StrView source) {
    TSNode top = node;
    TSNode parent = ts_node_parent(top);
    while (node_is(parent, "module_path") || node_is(parent, "extended_module_path")) {
        top = parent;
        parent = ts_node_parent(top);
    }
    const uint32_t start = ts_node_start_byte(top), end = ts_node_end_byte(node);
    return ocaml_lsp_split_path(sv_sub(source, start, end - start));
}

static TSNode qualifier(TSNode node, TSNode parent) {
    if (node_is(parent, "value_path") || node_is(parent, "type_constructor_path") ||
        node_is(parent, "constructor_path") || node_is(parent, "field_path") ||
        node_is(parent, "module_type_path") || node_is(parent, "class_path")) {
        TSNode path = ocaml_lsp_child_of_type(parent, "module_path");
        if (ts_node_is_null(path)) path = ocaml_lsp_child_of_type(parent, "extended_module_path");
        if (!ts_node_is_null(path) && ts_node_end_byte(path) <= ts_node_start_byte(node)) return path;
    }
    return (TSNode){0};
}

static const OcamlLocalBinding *definition_at(const OcamlLocalAnalysis *locals, TSNode node, bool last) {
    const TSPoint cursor = ts_node_start_point(node);
    const OcamlLocalBinding *result = NULL;
    for (size_t i = 0; i < locals->bindings.len; ++i) {
        const OcamlLocalBinding *binding = &locals->bindings.items[i];
        const TSPoint start = ts_node_start_point(binding->node);
        if (start.row != cursor.row || start.column != cursor.column) continue;
        result = binding;
        if (!last) break;
    }
    return result;
}

OcamlCursorTarget ocaml_lsp_cursor_target(TSNode root, StrView source, uint32_t cursor,
                                         const OcamlLocalAnalysis *locals) {
    OcamlCursorTarget result = {0};
    result.node = identifier_at(root, cursor, &result.kind);
    if (result.kind == OCAML_TARGET_NONE) return result;
    result.name = ocaml_lsp_node_text(result.node, source);
    const uint32_t byte = ts_node_start_byte(result.node);
    const TSNode parent = ts_node_parent(result.node);
    if (result.kind == OCAML_TARGET_MODULE) {
        result.module_definition = node_is(parent, "module_binding");
        result.path = path_up_to(result.node, source);
    } else if (result.kind == OCAML_TARGET_LABEL) {
        if (node_is(parent, "labeled_argument") && ts_node_named_child_count(parent) == 1) {
            result.binding = ocaml_lsp_binding_at(locals, result.name, byte);
        } else if (node_is(parent, "parameter")) {
            result.binding = definition_at(locals, result.node, true);
        }
    } else {
        const TSNode path = qualifier(result.node, parent);
        if (!ts_node_is_null(path)) {
            result.qualified = true;
            result.path = ocaml_lsp_split_path(ocaml_lsp_node_text(path, source));
        } else if (result.kind == OCAML_TARGET_VALUE) {
            result.binding = definition_at(locals, result.node, false);
            if (!result.binding && node_is(parent, "value_path"))
                result.binding = ocaml_lsp_binding_at(locals, result.name, byte);
        }
    }
    return result;
}

static uint32_t target_mask(OcamlTargetKind kind) {
    switch (kind) {
    case OCAML_TARGET_VALUE: return (UINT32_C(1) << OCAML_INDEX_VALUE) | (UINT32_C(1) << OCAML_INDEX_EXTERNAL);
    case OCAML_TARGET_TYPE: return UINT32_C(1) << OCAML_INDEX_TYPE;
    case OCAML_TARGET_CONSTRUCTOR:
        return (UINT32_C(1) << OCAML_INDEX_CONSTRUCTOR) | (UINT32_C(1) << OCAML_INDEX_EXCEPTION);
    case OCAML_TARGET_FIELD: return UINT32_C(1) << OCAML_INDEX_FIELD;
    case OCAML_TARGET_MODULE_TYPE: return UINT32_C(1) << OCAML_INDEX_MODULE_TYPE;
    case OCAML_TARGET_CLASS: return UINT32_C(1) << OCAML_INDEX_CLASS;
    case OCAML_TARGET_METHOD: return UINT32_C(1) << OCAML_INDEX_METHOD;
    default: return 0;
    }
}

static OcamlItemRef own_item(const OcamlTargetModel *model, TSNode node) {
    const TSPoint start = ts_node_start_point(node);
    return ocaml_lsp_item_at(model->outline, model->scope->local, (int)start.row, (int)start.column);
}

static OcamlResolveItem minimal_item(const OcamlTargetModel *model, OcamlItemRef item) {
    const OcamlOutlineItem view = model->describe(item);
    return (OcamlResolveItem){.item = item, .kind = (unsigned)view.kind, .name = view.name};
}

static void module_target(const OcamlTargetModel *model, const OcamlCursorTarget *cursor,
                          const StrView *path, size_t count, uint32_t byte, OcamlResolvedTarget *out) {
    const OcamlResolveScope *scope = model->scope;
    if (cursor && cursor->module_definition) {
        const OcamlItemRef own = own_item(model, cursor->node);
        if (own) {
            out->module_item = own;
            out->module_item_owner = scope->local;
            // Use alias/type metadata from the actual item, even for nested definitions.
            OcamlResolveItem item = model->resolve_item(own);
            out->module = ocaml_resolve_members(scope, item, scope->local, 0);
            out->module_name = str_from(cursor->name);
            out->module_definition = true;
            return;
        }
    }
    if (!count) return;
    out->module = ocaml_resolve_at(scope, path, count, byte);
    out->module_name = str_from(path[count - 1]);
    OcamlFoundItem found;
    if (count > 1) {
        const OcamlModuleRef parent = ocaml_resolve_at(scope, path, count - 1, byte);
        found = ocaml_resolve_find(scope, parent, path[count - 1], UINT32_C(1) << OCAML_INDEX_MODULE, 0);
    } else {
        found = ocaml_resolve_visible_module(scope, path[0], byte);
    }
    out->module_item = found.item.item;
    out->module_item_owner = found.module;
}

OcamlResolvedTarget ocaml_lsp_resolved_target(TSNode root, StrView source, uint32_t byte,
                                              const OcamlTargetModel *model) {
    const OcamlResolveScope *scope = model->scope;
    if (!scope->locals) return (OcamlResolvedTarget){0};
    OcamlCursorTarget cursor = ocaml_lsp_cursor_target(root, source, byte, scope->locals);
    OcamlResolvedTarget out = {.node = cursor.node, .name = cursor.name, .binding = cursor.binding};
    if (cursor.kind == OCAML_TARGET_NONE || cursor.kind == OCAML_TARGET_LABEL) return out;
    byte = ts_node_start_byte(cursor.node);
    if (cursor.kind == OCAML_TARGET_MODULE || cursor.qualified) {
        ARRAY(StrView) path = {0};
        array_reserve(&path, cursor.path.len);
        for (size_t i = 0; i < cursor.path.len; ++i) array_push(&path, str_view(&cursor.path.items[i]));
        if (cursor.kind == OCAML_TARGET_MODULE) {
            module_target(model, &cursor, path.items, path.len, byte, &out);
        } else {
            const OcamlModuleRef module = ocaml_resolve_at(scope, path.items, path.len, byte);
            out.found = ocaml_resolve_find(scope, module, cursor.name, target_mask(cursor.kind), 0);
            for (size_t i = 0; i < path.len; ++i) {
                if (out.qualifier.len) str_push(&out.qualifier, '.');
                str_append(&out.qualifier, path.items[i]);
            }
        }
        array_free(&path);
    } else {
        OcamlItemRef own = NULL;
        if (cursor.binding) {
            if (cursor.binding->top_level) own = own_item(model, cursor.binding->node);
        } else {
            own = own_item(model, cursor.node);
        }
        if (own) {
            out.found = (OcamlFoundItem){minimal_item(model, own), scope->local};
        } else if (!cursor.binding && cursor.kind != OCAML_TARGET_METHOD) {
            out.found = ocaml_resolve_unqualified(scope, cursor.name, target_mask(cursor.kind), byte,
                                                   cursor.kind != OCAML_TARGET_VALUE);
        }
    }
    strlist_free(&cursor.path);
    return out;
}

void ocaml_lsp_resolved_target_free(OcamlResolvedTarget *target) {
    str_free(&target->module_name);
    str_free(&target->qualifier);
}

static Str code_block(StrView text) {
    Str result = str_from_cstr("```ocaml\n");
    str_append(&result, text);
    str_append_cstr(&result, "\n```");
    return result;
}

static Str target_module_markdown(const OcamlTargetModel *model, const OcamlResolvedTarget *target) {
    const OcamlResolveScope *scope = model->scope;
    OcamlOutlineItem item = {0};
    if (target->module_item) item = model->describe(target->module_item);
    Str signature = STR_INIT;
    if (!target->module_item) {
        signature = str_from_cstr("module ");
        str_append(&signature, str_view(&target->module_name));
    }
    Str result = code_block(target->module_item ? item.signature : str_view(&signature));
    str_free(&signature);
    const OcamlResolveModule module = target->module ? scope->module(target->module) : (OcamlResolveModule){0};
    if (module.path.len && (!target->module_item || target->module_item_owner != target->module) &&
        (!target->module_item || !item.members || item.members != target->module)) {
        str_append_cstr(&result, "\n\n`");
        str_append(&result, path_basename(module.path));
        str_push(&result, '`');
    }
    Str markdown = ocaml_odoc_markdown(item.documentation.len ? item.documentation : module.documentation);
    if (markdown.len) {
        str_append_cstr(&result, "\n\n---\n\n");
        str_append(&result, str_view(&markdown));
    }
    str_free(&markdown);
    return result;
}

Str ocaml_lsp_target_markdown(const OcamlTargetModel *model, const OcamlResolvedTarget *target) {
    if (target->found.item.item) {
        const OcamlResolveScope *scope = model->scope;
        OcamlItemRef ref = target->found.item.item;
        OcamlOutlineItem item = model->describe(ref);
        StrView documentation = item.documentation;
        StrView qualifier = str_view(&target->qualifier);
        if (target->found.module == scope->local) {
            qualifier = (StrView){0};
            if (model->twin) {
                uint32_t kinds = UINT32_C(1) << item.kind;
                if (item.kind == OCAML_INDEX_VALUE || item.kind == OCAML_INDEX_EXTERNAL)
                    kinds = target_mask(OCAML_TARGET_VALUE);
                OcamlFoundItem twin = ocaml_resolve_find(scope, model->twin, item.name, kinds, 0);
                if (twin.item.item) {
                    ref = twin.item.item;
                    item = model->describe(ref);
                    if (item.documentation.len) documentation = item.documentation;
                }
            }
        }
        const OcamlResolveItem metadata = model->resolve_item(ref);
        const StrView kind = item.kind == OCAML_INDEX_CONSTRUCTOR ? SV_LIT("Constructor") :
                             item.kind == OCAML_INDEX_FIELD ? SV_LIT("Field") : SV_LIT("");
        return ocaml_odoc_item(item.signature.len ? item.signature : item.name, qualifier, kind, item.owner_type,
                              documentation, metadata.deprecated, metadata.deprecation);
    }
    if (target->binding) return code_block(str_view(&target->binding->display));
    if (target->module || target->module_definition) return target_module_markdown(model, target);
    return (Str){0};
}

Str ocaml_lsp_named_documentation(const OcamlTargetModel *model, StrView name, uint32_t byte) {
    StrList parts = ocaml_lsp_split_path(name);
    ARRAY(StrView) path = {0};
    array_reserve(&path, parts.len);
    bool all_modules = true;
    for (size_t i = 0; i < parts.len; ++i) {
        const StrView part = str_view(&parts.items[i]);
        array_push(&path, part);
        if (!part.len || !isupper((unsigned char)part.ptr[0])) all_modules = false;
    }
    const OcamlResolveScope *scope = model->scope;
    OcamlResolvedTarget target = {0};
    Str result = STR_INIT;
    if (path.len && all_modules) {
        module_target(model, NULL, path.items, path.len, byte, &target);
        if (target.module) {
            result = target_module_markdown(model, &target);
            OcamlFoundItems exports = ocaml_resolve_items(scope, target.module, 0);
            size_t values = 0;
            for (size_t i = 0; i < exports.len; ++i) {
                const OcamlResolveItem *item = &exports.items[i].item;
                if (item->kind != OCAML_INDEX_VALUE && item->kind != OCAML_INDEX_EXTERNAL) continue;
                if (values == 120) {
                    str_append_cstr(&result, ", ...");
                    break;
                }
                str_append_cstr(&result, values++ ? ", `" : "\n\n**Values:** `");
                str_append(&result, item->name);
                str_push(&result, '`');
            }
            array_free(&exports);
        }
        ocaml_lsp_resolved_target_free(&target);
        target = (OcamlResolvedTarget){0};
    }
    if (!result.len && path.len) {
        const StrView last = array_last(&path);
        const uint32_t values = target_mask(OCAML_TARGET_VALUE);
        if (path.len > 1) {
            const OcamlModuleRef module = ocaml_resolve_at(scope, path.items, path.len - 1, byte);
            target.found = ocaml_resolve_find(scope, module, last, values, 0);
            if (!target.found.item.item) target.found = ocaml_resolve_find(scope, module, last, 0, 0);
            for (size_t i = 0; i + 1 < path.len; ++i) {
                if (target.qualifier.len) str_push(&target.qualifier, '.');
                str_append(&target.qualifier, path.items[i]);
            }
            // Explicitly qualified documentation uses the requested item's own docs.
            OcamlResolveScope qualified = *scope;
            qualified.local = NULL;
            OcamlTargetModel explicit_model = *model;
            explicit_model.scope = &qualified;
            result = ocaml_lsp_target_markdown(&explicit_model, &target);
        } else {
            target.found = ocaml_resolve_unqualified(scope, last, values, byte, true);
            if (!target.found.item.item) target.found = ocaml_resolve_unqualified(scope, last, 0, byte, true);
            result = ocaml_lsp_target_markdown(model, &target);
        }
        ocaml_lsp_resolved_target_free(&target);
    }
    array_free(&path);
    strlist_free(&parts);
    return result;
}
