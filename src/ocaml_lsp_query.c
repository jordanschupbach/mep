#include "ocaml_lsp_query.h"

#include "ocaml_lsp_cache.h"

static OcamlResolveModule describe_module(OcamlModuleRef ref) {
    const OcamlIndexedModule *module = ref;
    return (OcamlResolveModule){str_view(&module->name), module->path, str_view(&module->doc),
                                module->items.len, module->includes.len, module->include_types.len,
                                module->path.len != 0, module->opaque, module->interface};
}

static OcamlResolveItem describe_item(OcamlItemRef ref) {
    const OcamlIndexedItem *item = ref;
    return (OcamlResolveItem){item, (unsigned)item->kind, str_view(&item->name), str_view(&item->alias),
                              str_view(&item->module_type), str_view(&item->deprecated), item->is_deprecated};
}

static OcamlResolveItem item_at(OcamlModuleRef ref, size_t index) {
    const OcamlIndexedModule *module = ref;
    return describe_item(&module->items.items[index]);
}

static OcamlModuleRef members(void *context, OcamlItemRef ref) {
    (void)context;
    const OcamlIndexedItem *item = ref;
    return item->members;
}

static StrView include_at(OcamlModuleRef ref, size_t index, bool type) {
    const OcamlIndexedModule *module = ref;
    return str_view(&(type ? &module->include_types : &module->includes)->items[index]);
}

static OcamlModuleRef keep(OcamlQuery *query, OcamlIndexedModule *module) {
    if (!module) return NULL;
    for (size_t i = 0; i < query->pinned.len; ++i)
        if (query->pinned.items[i] == module) return module;
    ocaml_index_retain(module);
    array_push(&query->pinned, module);
    return module;
}

static OcamlModuleRef load(void *context, StrView name) {
    OcamlQuery *query = context;
    return keep(query, ocaml_module_cache_load(name, &query->env));
}

static OcamlModuleRef stdlib(void *context) {
    return keep(context, ocaml_module_cache_stdlib());
}

static OcamlModuleRef builtin(void *context, StrView name) {
    return keep(context, ocaml_module_cache_builtin(name));
}

static OcamlModuleRef load_file(void *context, StrView path) {
    return keep(context, ocaml_module_cache_file(path));
}

static StrView parameter(OcamlItemRef ref, size_t index) {
    const OcamlIndexedItem *item = ref;
    return str_view(&item->param_names.items[index]);
}

static OcamlOutlineItem outline_item(OcamlItemRef ref) {
    const OcamlIndexedItem *item = ref;
    return (OcamlOutlineItem){item, item->members, item->kind, str_view(&item->name), str_view(&item->signature),
        str_view(&item->type), str_view(&item->owner_type), str_view(&item->doc), item->param_names.len,
        (int)item->sel_start.row, (int)item->sel_start.column, (int)item->sel_end.row, (int)item->sel_end.column};
}

static size_t outline_count(OcamlOutlineRef ref) {
    const OcamlIndexedModule *module = ref;
    return module->items.len;
}

static OcamlOutlineItem outline_at(OcamlOutlineRef ref, size_t index) {
    const OcamlIndexedModule *module = ref;
    return outline_item(&module->items.items[index]);
}

const OcamlOutlineModel *ocaml_index_outline_model(void) {
    static const OcamlOutlineModel model = {outline_count, outline_at};
    return &model;
}

void ocaml_query_init(OcamlQuery *query, const OcamlDocument *document) {
    *query = (OcamlQuery){0};
    array_reserve(&query->includes, document->include_dirs.len);
    for (size_t i = 0; i < document->include_dirs.len; ++i)
        array_push(&query->includes, str_view(&document->include_dirs.items[i]));
    query->env = (OcamlSearchEnv){str_view(&document->directory), query->includes.items, query->includes.len};
    query->scope = (OcamlResolveScope){query, document->module, describe_module, item_at, members, include_at,
                                      load, stdlib, builtin, OCAML_INDEX_MODULE, OCAML_INDEX_MODULE_TYPE,
                                      &document->locals};
    query->target = (OcamlTargetModel){&query->scope, ocaml_index_outline_model(), outline_item, describe_item,
                                      parameter, load_file, document->twin};
}

void ocaml_query_free(OcamlQuery *query) {
    for (size_t i = 0; i < query->pinned.len; ++i) ocaml_index_free(query->pinned.items[i]);
    array_free(&query->pinned);
    array_free(&query->includes);
}
