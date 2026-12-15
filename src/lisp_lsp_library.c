// Selects, merges, and retains the library indexes visible to a document.
#include "lisp_lsp_library.h"

#include "base/mem.h"
#include "lisp_lsp_library_path.h"
#include "lisp_lsp_library_select.h"

static StrList scan_cached_asds(StrView root, int depth, bool skip_dirs, int ttl_seconds) {
    return lisp_lib_cached_asds(root, depth, skip_dirs, ttl_seconds, lisp_lib_normalize_path);
}

static LispLibSelectedFile load_source(StrView path, StrView system) {
    LispLibCachedIndex *entry = lisp_lib_cached_source(path, system);
    if (!entry) return (LispLibSelectedFile){0};

    const LispLibIndexedSource *file = lisp_lib_cached_index_value(entry);
    LispLibSelectedFile selected = {.value = entry};
    for (size_t i = 0; i < file->source.packages.len; ++i) {
        const LispLibSourcePackage *package = &file->source.packages.items[i];
        strlist_push(&selected.packages, str_view(&package->name));
        for (size_t j = 0; j < package->nicknames.len; ++j)
            strlist_push(&selected.packages, str_view(&package->nicknames.items[j]));
    }
    return selected;
}

static void release_source(void *entry) { lisp_lib_cached_index_release(entry); }

static const LispLibSelectionOps selection_ops = {
    scan_cached_asds, lisp_lib_normalize_path, lisp_lib_cached_systems, load_source, release_source,
};

typedef struct LibraryIndex {
    LispLibSelectedFiles sources;
    LispLibView *view;
} LibraryIndex;

static void free_library(void *value) {
    LibraryIndex *library = value;
    lisp_lib_view_free(library->view);
    lisp_lib_selected_files_free(&library->sources, &selection_ops);
    free(library);
}

static LibraryIndex *build_library(LispLibSelectedFiles sources) {
    LibraryIndex *library = xcalloc(1, sizeof(*library));
    library->sources = sources;
    LispLibView *view = library->view = lisp_lib_view_new();

    for (size_t i = 0; i < sources.len; ++i) {
        const LispLibIndexedSource *file = lisp_lib_cached_index_value(sources.items[i]);
        for (size_t j = 0; j < file->source.packages.len; ++j) {
            const LispLibSourcePackage *package = &file->source.packages.items[j];
            lisp_lib_view_add_package(view, str_view(&package->name), package, file);
        }
    }
    for (size_t i = 0; i < sources.len; ++i) {
        const LispLibIndexedSource *file = lisp_lib_cached_index_value(sources.items[i]);
        for (size_t j = 0; j < file->source.packages.len; ++j) {
            const LispLibSourcePackage *package = &file->source.packages.items[j];
            for (size_t k = 0; k < package->nicknames.len; ++k)
                lisp_lib_view_add_nickname(view, str_view(&package->nicknames.items[k]),
                                           str_view(&package->name), package);
        }
        for (size_t j = 0; j < file->source.defs.len; ++j) {
            const LispLibSourceDef *def = &file->source.defs.items[j];
            lisp_lib_view_add_def(view, str_view(&def->package), str_view(&def->name), def, file);
        }
    }
    return library;
}

StrList lisp_lib_document_asds(StrView document) {
    return lisp_lib_discover_asds(document, scan_cached_asds, lisp_lib_normalize_path);
}

LispLibCachedIndex *lisp_lib_library_for(StrView document, const StrView *packages, size_t package_count,
                                       const StrView *systems, size_t system_count) {
    LispLibSelectedFiles sources =
        lisp_lib_select_files(document, packages, package_count, systems, system_count, &selection_ops);
    if (!sources.len) return NULL;

    ARRAY(const void *) key = {0};
    array_reserve(&key, sources.len);
    for (size_t i = 0; i < sources.len; ++i) array_push(&key, sources.items[i]);

    StrView directory = document.len ? lisp_lib_path_parent(document) : SV_LIT("-");
    LispLibCachedIndex *entry = lisp_lib_view_cache_get(directory, key.items, key.len);
    if (entry)
        lisp_lib_selected_files_free(&sources, &selection_ops);
    else
        entry = lisp_lib_view_cache_put(directory, key.items, key.len, build_library(sources), free_library);

    array_free(&key);
    return entry;
}

const LispLibView *lisp_lib_library_view(const LispLibCachedIndex *entry) {
    const LibraryIndex *library = lisp_lib_cached_index_value(entry);
    return library ? library->view : NULL;
}
