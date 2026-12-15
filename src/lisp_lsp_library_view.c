// Merged package and definition lookup for a Lisp library.
#include "lisp_lsp_library_view.h"

#include "base/array.h"
#include "base/map.h"
#include "base/mem.h"

typedef struct PackageLookup {
    const void *package;
    StrView primary;  // Borrows the name from the source package.
} PackageLookup;
typedef ARRAY(const void *) Definitions;

struct LispLibView {
    StrMap packages;
    IntMap package_files;
    IntMap def_files;
    StrMap defs;
};

LispLibView *lisp_lib_view_new(void) {
    LispLibView *view = xcalloc(1, sizeof(*view));
    strmap_init(&view->packages, sizeof(PackageLookup));
    intmap_init(&view->package_files, sizeof(const void *));
    intmap_init(&view->def_files, sizeof(const void *));
    strmap_init(&view->defs, sizeof(StrMap));
    return view;
}

static void add_alias(LispLibView *view, StrView name, StrView primary, const void *package, bool *added) {
    PackageLookup *slot = strmap_put(&view->packages, name, added);
    if (*added) *slot = (PackageLookup){package, primary};
}

void lisp_lib_view_add_package(LispLibView *view, StrView name, const void *package, const void *file) {
    bool added;
    add_alias(view, name, name, package, &added);
    if (added) {
        const void **owner = intmap_put(&view->package_files, (uintptr_t)package, NULL);
        *owner = file;
    }
}

void lisp_lib_view_add_nickname(LispLibView *view, StrView name, StrView primary, const void *package) {
    bool added;
    add_alias(view, name, primary, package, &added);
}

void lisp_lib_view_add_def(LispLibView *view, StrView package, StrView symbol, const void *def, const void *file) {
    const PackageLookup *found = strmap_get(&view->packages, package);
    if (found) package = found->primary;

    bool added;
    StrMap *symbols = strmap_put(&view->defs, package, &added);
    if (added) strmap_init(symbols, sizeof(Definitions));
    Definitions *definitions = strmap_put(symbols, symbol, NULL);
    array_push(definitions, def);

    const void **owner = intmap_put(&view->def_files, (uintptr_t)def, NULL);
    *owner = file;
}

const void *lisp_lib_view_package(const LispLibView *view, StrView name) {
    if (!view) return NULL;
    const PackageLookup *slot = strmap_get(&view->packages, name);
    return slot ? slot->package : NULL;
}

const void *lisp_lib_view_package_file(const LispLibView *view, const void *package) {
    if (!view) return NULL;
    const void *const *slot = intmap_get(&view->package_files, (uintptr_t)package);
    return slot ? *slot : NULL;
}

const void *lisp_lib_view_def_file(const LispLibView *view, const void *def) {
    if (!view) return NULL;
    const void *const *slot = intmap_get(&view->def_files, (uintptr_t)def);
    return slot ? *slot : NULL;
}

LispLibViewDefs lisp_lib_view_defs(const LispLibView *view, StrView package, StrView symbol) {
    const StrMap *symbols = view ? strmap_get(&view->defs, package) : NULL;
    const Definitions *defs = symbols ? strmap_get(symbols, symbol) : NULL;
    return defs ? (LispLibViewDefs){defs->items, defs->len} : (LispLibViewDefs){0};
}

StrList lisp_lib_view_symbols(const LispLibView *view, StrView package) {
    StrList result = {0};
    const StrMap *symbols = view ? strmap_get(&view->defs, package) : NULL;
    if (!symbols) return result;
    size_t *order = strmap_sorted_order(symbols);
    for (size_t i = 0; i < strmap_len(symbols); ++i) strlist_push(&result, strmap_key_at(symbols, order[i]));
    free(order);
    return result;
}

void lisp_lib_view_free(LispLibView *view) {
    if (!view) return;
    for (size_t i = 0; i < strmap_len(&view->defs); ++i) {
        StrMap *symbols = strmap_value_at(&view->defs, i);
        for (size_t j = 0; j < strmap_len(symbols); ++j) {
            Definitions *defs = strmap_value_at(symbols, j);
            array_free(defs);
        }
        strmap_free(symbols);
    }
    strmap_free(&view->defs);
    strmap_free(&view->packages);
    intmap_free(&view->package_files);
    intmap_free(&view->def_files);
    free(view);
}
