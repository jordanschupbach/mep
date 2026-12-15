#include "fortran_lsp_lookup.h"

#include "base/map.h"
#include "fortran_stmt_kinds.h"

enum { MAX_USE_DEPTH = 16 };

static const FortranLookupTarget missing = {NULL, -1};

static FortranLookupModule module_doc(const FortranLookupOps *ops, const void *doc, StrView name) {
    int scope = ops->module(doc, name);
    if (scope >= 0) return (FortranLookupModule){doc, scope};
    const void *import = ops->import(doc, name);
    if (import) {
        scope = ops->module(import, name);
        if (scope >= 0) return (FortranLookupModule){import, scope};
    }
    return (FortranLookupModule){NULL, -1};
}

static bool exported(const FortranLookupOps *ops, const void *doc, FortranLookupSymbol symbol) {
    if (symbol.attrs & FORTRAN_ATTR_PRIVATE) return false;
    if (symbol.attrs & FORTRAN_ATTR_PUBLIC) return true;
    return symbol.scope < 0 || !ops->scope(doc, symbol.scope).default_private;
}

static FortranLookupTarget export_of(const FortranLookupOps *ops, const void *doc, StrView module,
                                     StrView name, int depth);

FortranLookupTarget fortran_follow_use(const FortranLookupOps *ops, const void *doc, int id, int depth) {
    FortranLookupSymbol symbol = ops->symbol(doc, id);
    FortranLookupTarget local = {doc, id};
    if (!symbol.use) return local;
    size_t colon = sv_find_char(symbol.from, ':', 0);
    StrView module = sv_sub(symbol.from, 0, colon);
    StrView original = colon == SV_NPOS ? symbol.name : sv_tail(symbol.from, colon + 1);
    FortranLookupTarget target = export_of(ops, doc, module, original, depth + 1);
    return target.doc ? target : local;
}

static FortranLookupTarget inherited_export(const FortranLookupOps *ops, const void *doc, int scope,
                                             size_t count, StrView name, int depth) {
    for (size_t i = 0; i < count; i++) {
        FortranLookupUse use = ops->use(doc, scope, i);
        if (use.only || ops->hidden(use.renamed, name)) continue;
        FortranLookupTarget target = export_of(ops, doc, use.module, name, depth + 1);
        if (target.doc) return target;
    }
    return missing;
}

static FortranLookupTarget export_of(const FortranLookupOps *ops, const void *doc, StrView module,
                                     StrView name, int depth) {
    if (depth > MAX_USE_DEPTH) return missing;
    FortranLookupModule mod = module_doc(ops, doc, module);
    if (!mod.doc) return missing;
    FortranLookupScope scope = ops->scope(mod.doc, mod.scope);
    FortranLookupTarget local = missing;
    int id = ops->name(mod.doc, mod.scope, name);
    if (id >= 0) {
        FortranLookupSymbol symbol = ops->symbol(mod.doc, id);
        if (!exported(ops, mod.doc, symbol)) return missing;
        if (!symbol.placeholder) return fortran_follow_use(ops, mod.doc, id, depth);
        local = (FortranLookupTarget){mod.doc, id};
    }
    if (local.doc || !scope.default_private) {
        FortranLookupTarget target = inherited_export(ops, mod.doc, mod.scope, scope.use_count, name, depth);
        if (target.doc) return target;
    }
    return local;
}

FortranLookupTarget fortran_lookup_in(const FortranLookupOps *ops, const void *doc, int index, StrView name, int depth) {
    if (depth > MAX_USE_DEPTH) return missing;
    for (; index >= 0 && (size_t)index < ops->scope_count(doc);) {
        FortranLookupScope scope = ops->scope(doc, index);
        int id = ops->name(doc, index, name);
        if (id >= 0) {
            FortranLookupSymbol symbol = ops->symbol(doc, id);
            if (symbol.use) return fortran_follow_use(ops, doc, id, depth);
            if (!symbol.placeholder) return (FortranLookupTarget){doc, id};
        }
        FortranLookupTarget from_use = inherited_export(ops, doc, index, scope.use_count, name, depth);
        if (from_use.doc) return from_use;
        if (id >= 0) return (FortranLookupTarget){doc, id};
        if (scope.parent_module.ptr) {
            FortranLookupModule parent = module_doc(ops, doc, scope.parent_module);
            if (parent.doc && !(parent.doc == doc && parent.scope == index)) {
                FortranLookupTarget found = fortran_lookup_in(ops, parent.doc, parent.scope, name, depth + 1);
                if (found.doc) return found;
            }
        }
        if (scope.parent < 0 && index != 0) {
            int global = ops->name(doc, 0, name);
            return global >= 0 ? (FortranLookupTarget){doc, global} : missing;
        }
        index = scope.parent;
    }
    return missing;
}

typedef struct HiddenNames {
    const void *renamed;
    const struct HiddenNames *previous;
} HiddenNames;

typedef struct ExportWalk {
    const FortranLookupOps *ops;
    const void *caller, *doc;
    StrView module;
    int depth;
    const HiddenNames *hidden;
    StrMap *seen;
    FortranLookupExport emit;
    void *ctx;
} ExportWalk;

static void export_name(void *context, StrView name, int id) {
    ExportWalk *walk = context;
    const FortranLookupOps *ops = walk->ops;
    for (const HiddenNames *h = walk->hidden; h; h = h->previous) {
        if (h->renamed && ops->hidden(h->renamed, name)) return;
    }
    FortranLookupSymbol symbol = ops->symbol(walk->doc, id);
    if (!exported(ops, walk->doc, symbol) || strmap_has(walk->seen, name)) return;
    FortranLookupTarget target = symbol.placeholder ? export_of(ops, walk->caller, walk->module, name, walk->depth)
                                                   : fortran_follow_use(ops, walk->doc, id, walk->depth);
    if (!target.doc) return;
    strmap_put(walk->seen, name, NULL);
    walk->emit(walk->ctx, name, target);
}

static void walk_exports(ExportWalk walk) {
    if (walk.depth > MAX_USE_DEPTH) return;
    const FortranLookupOps *ops = walk.ops;
    FortranLookupModule mod = module_doc(ops, walk.caller, walk.module);
    if (!mod.doc) return;
    walk.doc = mod.doc;
    ops->names(mod.doc, mod.scope, export_name, &walk);
    FortranLookupScope scope = ops->scope(mod.doc, mod.scope);
    if (scope.default_private) return;
    for (size_t i = 0; i < scope.use_count; i++) {
        FortranLookupUse use = ops->use(mod.doc, mod.scope, i);
        if (use.only) continue;
        HiddenNames hidden = {use.renamed, walk.hidden};
        ExportWalk next = walk;
        next.caller = mod.doc;
        next.module = use.module;
        next.depth++;
        next.hidden = &hidden;
        walk_exports(next);
    }
}

void fortran_module_exports(const FortranLookupOps *ops, const void *doc, StrView module, const void *hidden,
                            FortranLookupExport emit, void *ctx) {
    StrMap seen;
    strmap_init(&seen, sizeof(bool));
    HiddenNames root = {hidden, NULL};
    ExportWalk walk = {.ops = ops, .caller = doc, .module = module, .hidden = &root, .seen = &seen, .emit = emit, .ctx = ctx};
    walk_exports(walk);
    strmap_free(&seen);
}
