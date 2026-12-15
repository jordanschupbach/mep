#include "lisp_lsp_library_query.h"

#include "base/sort.h"
#include "lisp_reader.h"

typedef struct RankedMethod {
    const LispLibSourceDef *def;
    size_t mentions;
} RankedMethod;
typedef ARRAY(RankedMethod) RankedMethods;
typedef ARRAY(StrView) NameQueue;

LispLibQuery lisp_lib_query(const LispReaderTree *tree, StrView path) {
    LispLibQuery query = {.refs = lisp_lsp_library_refs(tree)};
    query.entry = lisp_lsp_library_for_refs(path, &query.refs);
    if (query.entry) query.view = lisp_lib_library_view(query.entry);
    return query;
}

void lisp_lib_query_free(LispLibQuery *query) {
    if (query->entry) lisp_lib_cached_index_release(query->entry);
    lisp_lsp_library_refs_free(&query->refs);
    *query = (LispLibQuery){0};
}

static bool cl_package(StrView name) {
    return !name.len || sv_eq_cstr(name, "CL") || sv_eq_cstr(name, "COMMON-LISP");
}

const LispLibSourcePackage *lisp_lib_resolve_prefix(const LispLibView *view, const LispLibraryRefs *refs, StrView prefix) {
    if (!view || !prefix.len) return NULL;
    const Str *target = strmap_get(&refs->local_nicknames, prefix);
    return lisp_lib_view_package(view, target ? str_view(target) : prefix);
}

const LispLibSourcePackage *lisp_lib_symbol_package(const LispLibView *view, const LispLibraryRefs *refs,
                                                     const LispReaderNode *symbol) {
    if (!view || symbol->kind != LISP_READER_SYMBOL || symbol->uninterned) return NULL;
    StrView package = str_view(&symbol->package);
    if (sv_eq_cstr(package, "KEYWORD")) return NULL;
    if (package.len) return cl_package(package) ? NULL : lisp_lib_resolve_prefix(view, refs, package);
    for (size_t i = 0; i < refs->uses.len; ++i) {
        const LispLibSourcePackage *used = lisp_lib_resolve_prefix(view, refs, str_view(&refs->uses.items[i]));
        if (used && strmap_has(&used->exports, str_view(&symbol->name))) return used;
    }
    return NULL;
}

bool lisp_lib_is_class(LispLibSourceKind kind) {
    return kind == LISP_LIB_CLASS || kind == LISP_LIB_CONDITION || kind == LISP_LIB_STRUCT;
}

static bool has_class(const LispLibView *view, StrView pkg, StrView name) {
    LispLibViewDefs defs = lisp_lib_view_defs(view, pkg, name);
    for (size_t i = 0; i < defs.count; ++i) {
        const LispLibSourceDef *def = defs.items[i];
        if (lisp_lib_is_class(def->kind)) return true;
    }
    return false;
}

typedef struct InitSearch {
    const LispReaderNode *use;
    int best, line, col;
} InitSearch;

static bool before(int line, int col, LispReaderRange r) {
    return line < r.line || (line == r.line && col < r.col);
}

static void consider_init(InitSearch *search, const LispReaderTree *tree, int name_node, int init) {
    const LispReaderNode *name = &tree->nodes.items[name_node];
    if (name->kind != LISP_READER_SYMBOL || name->package.len ||
        !sv_eq(str_view(&name->name), str_view(&search->use->name))) return;
    LispReaderRange at = name->range;
    if (!before(at.line, at.col, search->use->range) || !before(search->line, search->col, at)) return;
    search->best = init;
    search->line = at.line;
    search->col = at.col;
}

static int binding_init(const LispReaderTree *tree, const LispReaderNode *use) {
    if (use->package.len) return -1;
    InitSearch search = {use, -1, -1, -1};
    for (size_t i = 0; i < tree->nodes.len; ++i) {
        const LispReaderNode *form = &tree->nodes.items[i];
        const LispReaderIndices *kids = &form->kids;
        if (form->kind != LISP_READER_LIST || kids->len < 3) continue;
        const LispReaderNode *head = &tree->nodes.items[kids->items[0]];
        if (head->kind != LISP_READER_SYMBOL || !cl_package(str_view(&head->package))) continue;
        StrView name = str_view(&head->name);
        if (sv_eq_cstr(name, "LET") || sv_eq_cstr(name, "LET*")) {
            if (!lisp_reader_range_contains(form->range, use->range.line, use->range.col)) continue;
            const LispReaderNode *bindings = &tree->nodes.items[kids->items[1]];
            if (bindings->kind != LISP_READER_LIST) continue;
            for (size_t j = 0; j < bindings->kids.len; ++j) {
                const LispReaderNode *pair = &tree->nodes.items[bindings->kids.items[j]];
                if (pair->kind == LISP_READER_LIST && pair->kids.len >= 2)
                    consider_init(&search, tree, pair->kids.items[0], pair->kids.items[1]);
            }
        } else if (sv_eq_cstr(name, "DEFPARAMETER") || sv_eq_cstr(name, "DEFVAR")) {
            consider_init(&search, tree, kids->items[1], kids->items[2]);
        } else if (sv_eq_cstr(name, "SETF") || sv_eq_cstr(name, "SETQ")) {
            for (size_t j = 1; j + 1 < kids->len; j += 2) consider_init(&search, tree, kids->items[j], kids->items[j + 1]);
        }
    }
    return search.best;
}

static StrView expression_class(const LispLibView *view, const LispLibraryRefs *refs,
                                const LispReaderTree *tree, int node, int depth) {
    if (node < 0 || depth > 4) return SV_LIT("");
    const LispReaderNode *n = &tree->nodes.items[node];
    if (n->kind == LISP_READER_SYMBOL) return expression_class(view, refs, tree, binding_init(tree, n), depth + 1);
    if (n->kind != LISP_READER_LIST || !n->kids.len) return SV_LIT("");
    const LispReaderNode *head = &tree->nodes.items[n->kids.items[0]];
    if (head->kind != LISP_READER_SYMBOL) return SV_LIT("");
    StrView name = str_view(&head->name);
    if (sv_eq_cstr(name, "MAKE-INSTANCE") && cl_package(str_view(&head->package)) && n->kids.len > 1) {
        const LispReaderNode *quoted = &tree->nodes.items[n->kids.items[1]];
        if (quoted->kind == LISP_READER_QUOTE && quoted->kids.len) {
            const LispReaderNode *type = &tree->nodes.items[quoted->kids.items[0]];
            const LispLibSourcePackage *pkg = lisp_lib_symbol_package(view, refs, type);
            StrView type_name = str_view(&type->name);
            if (pkg && has_class(view, str_view(&pkg->name), type_name)) return type_name;
        }
        return SV_LIT("");
    }
    const LispLibSourcePackage *package = lisp_lib_symbol_package(view, refs, head);
    if (!package) return SV_LIT("");
    StrView pkg = str_view(&package->name);
    if (sv_starts_with(name, SV_LIT("MAKE-")) && has_class(view, pkg, sv_tail(name, 5))) return sv_tail(name, 5);
    LispLibViewDefs defs = lisp_lib_view_defs(view, pkg, name);
    for (size_t i = 0; i < defs.count; ++i) {
        const LispLibSourceDef *def = defs.items[i];
        StrView returns = str_view(&def->returns);
        if (returns.len && has_class(view, pkg, returns)) return returns;
    }
    return SV_LIT("");
}

static StrView receiver_class(const LispLibView *view, const LispLibraryRefs *refs,
                              const LispReaderTree *tree, int node) {
    if (node < 0) return SV_LIT("");
    int parent = tree->nodes.items[node].parent;
    if (parent < 0) return SV_LIT("");
    const LispReaderNode *form = &tree->nodes.items[parent];
    if (form->kind != LISP_READER_LIST || form->kids.len < 2 || form->kids.items[0] != node) return SV_LIT("");
    return expression_class(view, refs, tree, form->kids.items[1], 0);
}

static const LispLibSourceDef *receiver_method(const LispLibView *view, StrView pkg, StrView receiver,
                                               const RankedMethods *methods) {
    const LispLibSourceDef *selected = NULL;
    NameQueue queue = {0};
    StrMap seen;
    strmap_init(&seen, 1);
    array_push(&queue, receiver);
    for (size_t i = 0; i < queue.len && i < 64 && !selected; ++i) {
        StrView name = queue.items[i];
        bool added;
        strmap_put(&seen, name, &added);
        if (!added) continue;
        for (size_t j = 0; j < methods->len; ++j) {
            const LispLibSourceDef *method = methods->items[j].def;
            if (sv_eq(str_view(&method->specializer), name)) {
                selected = method;
                break;
            }
        }
        if (selected) break;
        LispLibViewDefs defs = lisp_lib_view_defs(view, pkg, name);
        for (size_t j = 0; j < defs.count; ++j) {
            const LispLibSourceDef *def = defs.items[j];
            if (!lisp_lib_is_class(def->kind)) continue;
            for (size_t k = 0; k < def->supers.len; ++k) array_push(&queue, str_view(&def->supers.items[k]));
        }
    }
    array_free(&queue);
    strmap_free(&seen);
    return selected;
}

static int compare_mentions(const void *a, const void *b, void *ctx) {
    (void)ctx;
    const RankedMethod *left = a, *right = b;
    return (left->mentions < right->mentions) - (left->mentions > right->mentions);
}

static void rank_methods(RankedMethods *methods, const LispReaderTree *tree) {
    StrMap counts;
    strmap_init(&counts, sizeof(size_t));
    for (size_t i = 0; i < tree->nodes.len; ++i) {
        const LispReaderNode *symbol = &tree->nodes.items[i];
        if (symbol->kind != LISP_READER_SYMBOL) continue;
        StrView name = str_view(&symbol->name);
        ++*(size_t *)strmap_put(&counts, name, NULL);
        if (sv_starts_with(name, SV_LIT("MAKE-"))) ++*(size_t *)strmap_put(&counts, sv_tail(name, 5), NULL);
    }
    for (size_t i = 0; i < methods->len; ++i) {
        RankedMethod *m = &methods->items[i];
        const size_t *count = strmap_get(&counts, str_view(&m->def->specializer));
        if (count) m->mentions = *count;
    }
    strmap_free(&counts);
    sort_stable(methods->items, methods->len, sizeof(*methods->items), compare_mentions, NULL);
}

LispLibMethodChoice lisp_lib_choose_method(const LispLibView *view, const LispLibraryRefs *refs,
                                         const LispReaderTree *tree, StrView pkg, StrView name, int node) {
    LispLibMethodChoice out = {0};
    RankedMethods methods = {0};
    LispLibViewDefs defs = lisp_lib_view_defs(view, pkg, name);
    for (size_t i = 0; i < defs.count; ++i) {
        const LispLibSourceDef *def = defs.items[i];
        if (def->kind == LISP_LIB_GENERIC && !out.generic) out.generic = def;
        if ((def->kind == LISP_LIB_METHOD || def->kind == LISP_LIB_ACCESSOR) && def->specializer.len) {
            RankedMethod method = {.def = def};
            array_push(&methods, method);
        }
    }
    if (!methods.len) return out;
    StrView receiver = receiver_class(view, refs, tree, node);
    if (receiver.len) {
        out.method = receiver_method(view, pkg, receiver, &methods);
        if (out.method) out.receiver = receiver;
    }
    rank_methods(&methods, tree);
    if (!out.method) out.method = methods.items[0].def;
    StrMap listed;
    strmap_init(&listed, 1);
    strmap_put(&listed, str_view(&out.method->specializer), NULL);
    for (size_t i = 0; i < methods.len; ++i) {
        StrView specializer = str_view(&methods.items[i].def->specializer);
        bool added;
        strmap_put(&listed, specializer, &added);
        if (added) strlist_push(&out.others, specializer);
    }
    strmap_free(&listed);
    array_free(&methods);
    return out;
}
