#include "ocaml_lsp_navigation.h"

#include "base/fs.h"
#include "ocaml_lsp_loadpath.h"

static OcamlNavigationRange node_range(TSNode node) {
    const TSPoint start = ts_node_start_point(node), end = ts_node_end_point(node);
    return (OcamlNavigationRange){(int)start.row, (int)start.column, (int)end.row, (int)end.column};
}

static OcamlNavigationRange item_range(const OcamlTargetModel *model, OcamlItemRef item) {
    const OcamlOutlineItem info = model->describe(item);
    return (OcamlNavigationRange){info.line, info.column, info.end_line, info.end_column};
}

static Str implementation_path(StrView path) {
    if (!ocaml_loadpath_is_interface(path)) return (Str){0};
    Str filename = str_from(sv_sub(path, 0, path.len - 1)); // .mli becomes .ml
    if (!fs_exists(str_cstr(&filename))) str_free(&filename);
    return filename;
}

static uint32_t value_kinds(void) {
    return (UINT32_C(1) << OCAML_INDEX_VALUE) | (UINT32_C(1) << OCAML_INDEX_EXTERNAL);
}

static bool value_item(unsigned kind) {
    return kind == OCAML_INDEX_VALUE || kind == OCAML_INDEX_EXTERNAL;
}

static OcamlLocation location(StrView path, StrView document_path, OcamlNavigationRange range) {
    return (OcamlLocation){.range = range, .found = true,
                           .path = sv_eq(path, document_path) ? (Str){0} : str_from(path)};
}

static OcamlLocation locate_item(const OcamlTargetModel *model, OcamlItemRef item, OcamlModuleRef owner,
                                 StrView document_path, bool declaration) {
    const OcamlResolveScope *scope = model->scope;
    const OcamlOutlineItem info = model->describe(item);
    const OcamlNavigationRange range = {info.line, info.column, info.end_line, info.end_column};
    if (owner == scope->local) {
        if (declaration && model->twin) {
            const uint32_t kinds = value_item((unsigned)info.kind) ? value_kinds() : UINT32_C(1) << info.kind;
            const OcamlFoundItem twin = ocaml_resolve_find(scope, model->twin, info.name, kinds, 0);
            if (twin.item.item && twin.module)
                return location(scope->module(twin.module).path, (StrView){0}, item_range(model, twin.item.item));
        }
        return location((StrView){0}, document_path, range);
    }
    if (!owner) return (OcamlLocation){0};
    const StrView path = scope->module(owner).path;
    if (!path.len) return (OcamlLocation){0};
    if (!declaration) {
        Str filename = implementation_path(path);
        if (filename.len) {
            const OcamlModuleRef impl = model->load_file(scope->context, str_view(&filename));
            const OcamlOutlineRef match = ocaml_lsp_implementation_item(model->outline, impl, info.name, info.kind);
            if (match) {
                OcamlLocation result = location(str_view(&filename), document_path, item_range(model, match));
                str_free(&filename);
                return result;
            }
            str_free(&filename);
        }
    }
    return location(path, document_path, range);
}

OcamlLocation ocaml_lsp_locate(const OcamlTargetModel *model, const OcamlResolvedTarget *target,
                               StrView document_path, bool declaration) {
    const OcamlResolveScope *scope = model->scope;
    if (target->found.item.item)
        return locate_item(model, target->found.item.item, target->found.module, document_path, declaration);
    if (target->binding)
        return location((StrView){0}, document_path, node_range(target->binding->node));
    if (!target->module && !target->module_definition) return (OcamlLocation){0};
    if (target->module_item && target->module_item_owner == scope->local)
        return location((StrView){0}, document_path, item_range(model, target->module_item));
    if (target->module_item && target->module_item_owner &&
        scope->module(target->module_item_owner).path.len && model->describe(target->module_item).members) {
        return locate_item(model, target->module_item, target->module_item_owner, document_path, declaration);
    }
    // For aliases in another file, point at the resolved target file itself.
    if (!target->module) return (OcamlLocation){0};
    const StrView path = scope->module(target->module).path;
    if (!path.len) return (OcamlLocation){0};
    Str implementation = declaration ? (Str){0} : implementation_path(path);
    OcamlLocation result = location(implementation.len ? str_view(&implementation) : path, document_path,
                                    (OcamlNavigationRange){0});
    str_free(&implementation);
    return result;
}

static void add_reference(OcamlReferences *out, OcamlNavigationRange range, bool definition) {
    const OcamlReference reference = {range, definition};
    array_push(out, reference);
}

OcamlReferences ocaml_lsp_references(const OcamlTargetModel *model, const OcamlResolvedTarget *target) {
    OcamlReferences out = {0};
    const OcamlResolveScope *scope = model->scope;
    const OcamlLocalAnalysis *locals = scope->locals;
    if (target->binding) {
        add_reference(&out, node_range(target->binding->node), true);
        const int index = (int)(target->binding - locals->bindings.items);
        for (size_t i = 0; i < locals->refs.len; ++i) {
            const OcamlLocalReference *ref = &locals->refs.items[i];
            if (ref->binding == index) add_reference(&out, node_range(ref->node), false);
        }
        return out;
    }
    const OcamlResolveItem found = target->found.item;
    if (!found.item) return out;
    if (target->found.module == scope->local)
        add_reference(&out, item_range(model, found.item), true);
    if (!value_item(found.kind)) return out;
    for (size_t i = 0; i < locals->qualified_refs.len; ++i) {
        const OcamlQualifiedReference *ref = &locals->qualified_refs.items[i];
        if (!sv_eq(ref->name, found.name)) continue;
        ARRAY(StrView) path = {0};
        array_reserve(&path, ref->path.len);
        for (size_t j = 0; j < ref->path.len; ++j) array_push(&path, str_view(&ref->path.items[j]));
        const OcamlModuleRef module = ocaml_resolve_at(scope, path.items, path.len, ts_node_start_byte(ref->node));
        array_free(&path);
        const OcamlFoundItem candidate = ocaml_resolve_find(scope, module, ref->name, value_kinds(), 0);
        if (candidate.item.item == found.item) add_reference(&out, node_range(ref->node), false);
    }
    for (size_t i = 0; i < locals->refs.len; ++i) {
        const OcamlLocalReference *ref = &locals->refs.items[i];
        if (ref->binding >= 0 || !sv_eq(ref->name, found.name)) continue;
        const OcamlFoundItem candidate = ocaml_resolve_unqualified(scope, ref->name, value_kinds(),
                                                                  ts_node_start_byte(ref->node), false);
        if (candidate.item.item == found.item) add_reference(&out, node_range(ref->node), false);
    }
    return out;
}
