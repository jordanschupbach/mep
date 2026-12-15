#include "ocaml_lsp_resolve.h"

#include "base/map.h"
#include "base/sort.h"
#include "ocaml_lsp_source.h"

enum { MAX_RESOLUTION_DEPTH = 16 };

static uint32_t kind_bit(unsigned kind) {
    return UINT32_C(1) << kind;
}

static OcamlModuleRef found_members(const OcamlResolveScope *scope, OcamlFoundItem found, int depth) {
    return found.item.item ? ocaml_resolve_members(scope, found.item, found.module, depth) : NULL;
}

static OcamlModuleRef follow(const OcamlResolveScope *scope, OcamlModuleRef module, const StrView *path,
                              size_t count, int depth) {
    for (size_t i = 0; module && i < count; ++i) {
        OcamlFoundItem found = ocaml_resolve_find(scope, module, path[i], kind_bit(scope->module_kind), depth);
        module = found_members(scope, found, depth);
    }
    return module;
}

static OcamlModuleRef resolve_in(const OcamlResolveScope *scope, OcamlModuleRef owner, const StrView *path,
                                size_t count, OcamlItemRef except, int depth) {
    if (!count || depth > MAX_RESOLUTION_DEPTH) return NULL;
    if (owner) {
        const size_t items = scope->module(owner).items;
        for (size_t i = items; i-- > 0;) {
            OcamlResolveItem item = scope->item(owner, i);
            if (item.item == except || item.kind != scope->module_kind || !sv_eq(item.name, path[0])) continue;
            OcamlModuleRef module = ocaml_resolve_members(scope, item, owner, depth + 1);
            module = follow(scope, module, path + 1, count - 1, depth + 1);
            if (module) return module;
            break;
        }
    }
    return ocaml_resolve_path(scope, path, count, depth + 1);
}

typedef ARRAY(StrView) PathViews;

static PathViews path_views(const StrList *parts) {
    PathViews out = {0};
    array_reserve(&out, parts->len);
    for (size_t i = 0; i < parts->len; ++i) array_push(&out, str_view(&parts->items[i]));
    return out;
}

static OcamlModuleRef resolve_dotted(const OcamlResolveScope *scope, OcamlModuleRef owner, StrView dotted,
                                    OcamlItemRef except, int depth) {
    StrList parts = ocaml_lsp_split_path(dotted);
    PathViews path = path_views(&parts);
    OcamlModuleRef module = resolve_in(scope, owner, path.items, path.len, except, depth);
    array_free(&path);
    strlist_free(&parts);
    return module;
}

static OcamlModuleRef resolve_type(const OcamlResolveScope *scope, OcamlModuleRef owner, StrView dotted, int depth) {
    if (depth > MAX_RESOLUTION_DEPTH) return NULL;
    StrList parts = ocaml_lsp_split_path(dotted);
    PathViews path = path_views(&parts);
    OcamlModuleRef module = NULL;
    if (path.len) {
        const StrView last = array_last(&path);
        OcamlModuleRef holder = scope->local;
        if (path.len > 1) {
            holder = resolve_in(scope, owner, path.items, path.len - 1, NULL, depth + 1);
        } else if (owner) {
            const size_t items = scope->module(owner).items;
            for (size_t i = items; i-- > 0;) {
                OcamlResolveItem item = scope->item(owner, i);
                if (item.kind != scope->module_type_kind || !sv_eq(item.name, last)) continue;
                module = ocaml_resolve_members(scope, item, owner, depth + 1);
                holder = NULL;
                break;
            }
        }
        if (holder) {
            OcamlFoundItem found = ocaml_resolve_find(scope, holder, last, kind_bit(scope->module_type_kind), depth + 1);
            module = found_members(scope, found, depth + 1);
        }
    }
    array_free(&path);
    strlist_free(&parts);
    return module;
}

OcamlModuleRef ocaml_resolve_members(const OcamlResolveScope *scope, OcamlResolveItem item,
                                      OcamlModuleRef owner, int depth) {
    if (depth > MAX_RESOLUTION_DEPTH) return NULL;
    const OcamlModuleRef nested = scope->members(scope->context, item.item);
    if (nested) {
        const OcamlResolveModule members = scope->module(nested);
        if (members.items || members.includes || members.include_types || !item.alias.len) {
            if (item.module_type.len && !members.items) {
                OcamlModuleRef type = resolve_type(scope, owner, item.module_type, depth + 1);
                if (type) return type;
            }
            return nested;
        }
    }
    if (item.module_type.len) {
        OcamlModuleRef type = resolve_type(scope, owner, item.module_type, depth + 1);
        if (type) return type;
    }
    if (item.alias.len) return resolve_dotted(scope, owner, item.alias, item.item, depth + 1);
    return nested;
}

OcamlModuleRef ocaml_resolve_path(const OcamlResolveScope *scope, const StrView *path, size_t count, int depth) {
    if (!count || depth > MAX_RESOLUTION_DEPTH) return NULL;
    OcamlResolveScope global = *scope;
    global.local = NULL;
    const StrView first = path[0];
    OcamlModuleRef module = NULL;
    const uint32_t modules = kind_bit(scope->module_kind);
    if (scope->local) {
        OcamlFoundItem found = ocaml_resolve_find(&global, scope->local, first, modules, depth + 1);
        module = found_members(scope, found, depth + 1);
    }
    if (!module) module = scope->load(scope->context, first);
    if (!module) {
        OcamlModuleRef stdlib = scope->stdlib(scope->context);
        if (stdlib && !sv_eq(scope->module(stdlib).name, first)) {
            OcamlFoundItem found = ocaml_resolve_find(&global, stdlib, first, modules, depth + 1);
            module = found_members(&global, found, depth + 1);
        }
    }
    if (!module) module = scope->fallback(scope->context, first);
    return follow(scope, module, path + 1, count - 1, depth + 1);
}

static OcamlModuleRef included(const OcamlResolveScope *scope, OcamlModuleRef module, size_t index,
                                bool type, int depth) {
    const StrView name = scope->include(module, index, type);
    return type ? resolve_type(scope, module, name, depth) : resolve_dotted(scope, module, name, NULL, depth);
}

OcamlFoundItem ocaml_resolve_find(const OcamlResolveScope *scope, OcamlModuleRef module, StrView name,
                                    uint32_t kinds, int depth) {
    if (!module || depth > MAX_RESOLUTION_DEPTH) return (OcamlFoundItem){0};
    const OcamlResolveModule info = scope->module(module);
    for (size_t i = info.items; i-- > 0;) {
        OcamlResolveItem item = scope->item(module, i);
        if ((!kinds || (kinds & kind_bit(item.kind))) && sv_eq(item.name, name))
            return (OcamlFoundItem){item, module};
    }
    for (int type = 0; type <= 1; ++type) {
        for (size_t i = type ? info.include_types : info.includes; i-- > 0;) {
            OcamlModuleRef inc = included(scope, module, i, type != 0, depth + 1);
            if (inc == module) continue;
            OcamlFoundItem found = ocaml_resolve_find(scope, inc, name, kinds, depth + 1);
            if (found.item.item) return found;
        }
    }
    return (OcamlFoundItem){0};
}

static void add_item(OcamlFoundItems *out, StrMap *seen, OcamlFoundItem found) {
    uint32_t *kinds = strmap_put(seen, found.item.name, NULL);
    const uint32_t bit = kind_bit(found.item.kind);
    if (!(*kinds & bit)) {
        *kinds |= bit;
        array_push(out, found);
    }
}

OcamlFoundItems ocaml_resolve_items(const OcamlResolveScope *scope, OcamlModuleRef module, int depth) {
    OcamlFoundItems out = {0};
    if (!module || depth > MAX_RESOLUTION_DEPTH) return out;
    StrMap seen;
    strmap_init(&seen, sizeof(uint32_t));
    const OcamlResolveModule info = scope->module(module);
    for (size_t i = info.items; i-- > 0;) {
        OcamlResolveItem item = scope->item(module, i);
        add_item(&out, &seen, (OcamlFoundItem){item, module});
    }
    for (int type = 0; type <= 1; ++type) {
        for (size_t i = type ? info.include_types : info.includes; i-- > 0;) {
            OcamlModuleRef inc = included(scope, module, i, type != 0, depth + 1);
            if (inc == module) continue;
            OcamlFoundItems exports = ocaml_resolve_items(scope, inc, depth + 1);
            for (size_t j = 0; j < exports.len; ++j) add_item(&out, &seen, exports.items[j]);
            array_free(&exports);
        }
    }
    strmap_free(&seen);
    for (size_t i = 0; i < out.len / 2; ++i) {
        const size_t opposite = out.len - i - 1;
        const OcamlFoundItem item = out.items[i];
        out.items[i] = out.items[opposite];
        out.items[opposite] = item;
    }
    return out;
}

enum { MAX_OPEN_DEPTH = 8 };

static OcamlModuleRef resolve_at(const OcamlResolveScope *scope, const StrView *path, size_t count,
                                 uint32_t byte, int depth);

static int latest_open_first(const void *a, const void *b, void *context) {
    (void)context;
    const OcamlLocalOpen *const *first = a;
    const OcamlLocalOpen *const *second = b;
    return ((*first)->start < (*second)->start) - ((*first)->start > (*second)->start);
}

static OcamlOpenModules user_opens(const OcamlResolveScope *scope, uint32_t byte, int depth) {
    OcamlOpenModules modules = {0};
    if (!scope->locals || depth > MAX_OPEN_DEPTH) return modules;
    ARRAY(const OcamlLocalOpen *) live = {0};
    for (size_t i = 0; i < scope->locals->opens.len; ++i) {
        const OcamlLocalOpen *open = &scope->locals->opens.items[i];
        if (byte >= open->start && byte <= open->end) array_push(&live, open);
    }
    sort_like_std(live.items, live.len, sizeof *live.items, latest_open_first, NULL);
    for (size_t i = 0; i < live.len; ++i) {
        const OcamlLocalOpen *open = live.items[i];
        PathViews path = path_views(&open->path);
        OcamlModuleRef module = resolve_at(scope, path.items, path.len, open->at, depth + 1);
        if (module) array_push(&modules, module);
        array_free(&path);
    }
    array_free(&live);
    return modules;
}

OcamlOpenModules ocaml_resolve_opens(const OcamlResolveScope *scope, uint32_t byte, bool stdlib) {
    OcamlOpenModules modules = user_opens(scope, byte, 0);
    if (stdlib) {
        OcamlModuleRef module = scope->stdlib(scope->context);
        if (module) array_push(&modules, module);
    }
    return modules;
}

static OcamlFoundItem visible_module(const OcamlResolveScope *scope, StrView name, uint32_t byte, int depth) {
    const uint32_t kind = kind_bit(scope->module_kind);
    OcamlFoundItem found = ocaml_resolve_find(scope, scope->local, name, kind, 0);
    if (found.item.item) return found;
    OcamlOpenModules modules = user_opens(scope, byte, depth);
    for (size_t i = 0; i < modules.len; ++i) {
        found = ocaml_resolve_find(scope, modules.items[i], name, kind, 0);
        if (found.item.item) break;
    }
    array_free(&modules);
    return found;
}

OcamlFoundItem ocaml_resolve_visible_module(const OcamlResolveScope *scope, StrView name, uint32_t byte) {
    return visible_module(scope, name, byte, 0);
}

static OcamlModuleRef resolve_at(const OcamlResolveScope *scope, const StrView *path, size_t count,
                                 uint32_t byte, int depth) {
    if (!count) return NULL;
    const OcamlFoundItem found = visible_module(scope, path[0], byte, depth);
    if (!found.item.item) return ocaml_resolve_path(scope, path, count, 0);
    return follow(scope, found_members(scope, found, 0), path + 1, count - 1, 0);
}

OcamlModuleRef ocaml_resolve_at(const OcamlResolveScope *scope, const StrView *path, size_t count, uint32_t byte) {
    return resolve_at(scope, path, count, byte, 0);
}

OcamlFoundItem ocaml_resolve_unqualified(const OcamlResolveScope *scope, StrView name, uint32_t kinds,
                                        uint32_t byte, bool include_local) {
    OcamlFoundItem found = {0};
    if (include_local) {
        found = ocaml_resolve_find(scope, scope->local, name, kinds, 0);
        if (found.item.item) return found;
    }
    OcamlOpenModules modules = ocaml_resolve_opens(scope, byte, true);
    for (size_t i = 0; i < modules.len; ++i) {
        found = ocaml_resolve_find(scope, modules.items[i], name, kinds, 0);
        if (found.item.item) break;
    }
    array_free(&modules);
    return found;
}
