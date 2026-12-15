#include "fortran_lsp_module_index.h"
#include "fortran_lsp_text.h"
#include "fortran_lsp_module_files.h"

#include "base/fs.h"
#include "base/map.h"
#include "base/mem.h"

#include <stdlib.h>

typedef struct FileModules {
    int64_t mtime;
    uint64_t size;
    StrList names;
} FileModules;

typedef struct Parsed {
    int64_t mtime;
    uint64_t size;
    void *document;
} Parsed;

struct FortranIndex {
    FortranIndexOps ops;
    void *context;
    Str root;
    StrMap workspace, workspace_paths, open, modules, parsed, loading;
    size_t workspace_files;
};

FortranIndex *fortran_index_new(const FortranIndexOps *ops, void *context) {
    FortranIndex *index = xcalloc(1, sizeof(*index));
    index->ops = *ops;
    index->context = context;
    strmap_init(&index->workspace, sizeof(Str));
    strmap_init(&index->workspace_paths, sizeof(bool));
    strmap_init(&index->open, sizeof(void *));
    strmap_init(&index->modules, sizeof(FileModules));
    strmap_init(&index->parsed, sizeof(Parsed));
    strmap_init(&index->loading, sizeof(bool));
    return index;
}

static void release_document(const FortranIndex *index, void *document) {
    if (document) index->ops.release(document);
}

static void clear_workspace(FortranIndex *index) {
    for (size_t i = 0; i < strmap_len(&index->workspace); ++i) str_free(strmap_value_at(&index->workspace, i));
    strmap_clear(&index->workspace);
    strmap_clear(&index->workspace_paths);
    index->workspace_files = 0;
}

void fortran_index_free(FortranIndex *index) {
    clear_workspace(index);
    for (size_t i = 0; i < strmap_len(&index->modules); ++i) {
        FileModules *entry = strmap_value_at(&index->modules, i);
        strlist_free(&entry->names);
    }
    for (size_t i = 0; i < strmap_len(&index->parsed); ++i) {
        Parsed *entry = strmap_value_at(&index->parsed, i);
        release_document(index, entry->document);
    }
    for (size_t i = 0; i < strmap_len(&index->open); ++i) {
        void **entry = strmap_value_at(&index->open, i);
        release_document(index, *entry);
    }
    strmap_free(&index->workspace);
    strmap_free(&index->workspace_paths);
    strmap_free(&index->open);
    strmap_free(&index->modules);
    strmap_free(&index->parsed);
    strmap_free(&index->loading);
    str_free(&index->root);
    free(index);
}

static bool file_stamp(const char *path, int64_t *mtime, uint64_t *size) {
    return fs_mtime_ns(path, mtime) && fs_file_size(path, size);
}

static const StrList *modules_of_file(FortranIndex *index, const Str *path) {
    static const StrList empty = {0};
    int64_t mtime = 0;
    uint64_t size = 0;
    if (!file_stamp(str_cstr(path), &mtime, &size)) return &empty;
    bool added;
    FileModules *entry = strmap_put(&index->modules, str_view(path), &added);
    if (!added && entry->mtime == mtime && entry->size == size) return &entry->names;
    strlist_free(&entry->names);
    Str text = STR_INIT;
    if (fs_read_file(str_cstr(path), &text)) entry->names = fortran_lsp_scan_modules(str_view(&text));
    str_free(&text);
    entry->mtime = mtime;
    entry->size = size;
    return &entry->names;
}

static void register_file(FortranIndex *index, const Str *path) {
    strmap_put(&index->workspace_paths, str_view(path), NULL);
    const StrList *names = modules_of_file(index, path);
    for (size_t i = 0; i < names->len; ++i) {
        bool added;
        Str *entry = strmap_put(&index->workspace, str_view(&names->items[i]), &added);
        if (added) *entry = str_from(str_view(path));
    }
}

void fortran_index_set_root(FortranIndex *index, StrView root) {
    str_set(&index->root, root);
    clear_workspace(index);
    StrList files = fortran_module_workspace_files(root);
    for (size_t i = 0; i < files.len; ++i) register_file(index, &files.items[i]);
    index->workspace_files = files.len;
    strlist_free(&files);
}

void fortran_index_set_open(FortranIndex *index, StrView path, void *document) {
    void **slot = strmap_put(&index->open, path, NULL);
    release_document(index, *slot);
    *slot = document;
}

void fortran_index_close(FortranIndex *index, StrView path) {
    void *old = NULL;
    if (strmap_remove(&index->open, path, &old)) release_document(index, old);
}

void fortran_index_refresh(FortranIndex *index, StrView path) {
    if ((!index->root.len || !sv_starts_with(path, str_view(&index->root))) &&
        !strmap_has(&index->workspace_paths, path)) return;
    for (size_t i = 0; i < strmap_len(&index->workspace);) {
        Str *value = strmap_value_at(&index->workspace, i);
        if (sv_eq(str_view(value), path)) {
            str_free(value);
            strmap_remove(&index->workspace, strmap_key_at(&index->workspace, i), NULL);
        } else {
            ++i;
        }
    }
    Str file = str_from(path);
    register_file(index, &file);
    str_free(&file);
}

size_t fortran_index_workspace_files(const FortranIndex *index) {
    return index->workspace_files;
}

StrList fortran_index_search_dirs(const FortranIndex *index, StrView from_path) {
    return fortran_module_search_dirs(str_view(&index->root), from_path, getenv("MEP_FORTRAN_PATH"),
                                      getenv("FFLAGS"), getenv("FCFLAGS"));
}

static bool has_name(const StrList *names, StrView module) {
    for (size_t i = 0; i < names->len; ++i) {
        if (sv_eq(str_view(&names->items[i]), module)) return true;
    }
    return false;
}

static bool defines(const FortranIndex *index, const void *doc, StrView module) {
    if (!doc) return false;
    StrList names = index->ops.document_modules(doc);
    const bool found = has_name(&names, module);
    strlist_free(&names);
    return found;
}

static void *load(FortranIndex *index, const Str *path) {
    const StrView key = str_view(path);
    void **opened = strmap_get(&index->open, key);
    if (opened) return *opened;
    int64_t mtime = 0;
    uint64_t size = 0;
    if (!file_stamp(str_cstr(path), &mtime, &size)) return NULL;
    Parsed *entry = strmap_get(&index->parsed, key);
    if (entry && entry->mtime == mtime && entry->size == size) return entry->document;
    if (strmap_has(&index->loading, key)) return NULL;
    Str text = STR_INIT;
    if (!fs_read_file(str_cstr(path), &text)) {
        str_free(&text);
        return NULL;
    }
    strmap_put(&index->loading, key, NULL);
    void *doc = index->ops.analyze(index, index->context, key, str_view(&text));
    str_free(&text);
    strmap_remove(&index->loading, key, NULL);
    entry = strmap_put(&index->parsed, key, NULL);
    release_document(index, entry->document);
    *entry = (Parsed){mtime, size, doc};
    return doc;
}

void *fortran_index_find(FortranIndex *index, StrView module, StrView from_path) {
    Str lower = str_from(module);
    for (size_t i = 0; i < lower.len; ++i) {
        const char ch = lower.ptr[i];
        if (ch >= 'A' && ch <= 'Z') lower.ptr[i] = (char)(ch - 'A' + 'a');
    }
    const StrView name = str_view(&lower);
    void *found = NULL;
    const size_t open_count = strmap_len(&index->open);
    size_t *order = strmap_sorted_order(&index->open);
    for (size_t i = 0; i < open_count && !found; ++i) {
        if (sv_eq(strmap_key_at(&index->open, order[i]), from_path)) continue;
        void **slot = strmap_value_at(&index->open, order[i]);
        if (defines(index, *slot, name)) found = *slot;
    }
    free(order);
    const Str *workspace_file = strmap_get(&index->workspace, name);
    if (!found && workspace_file && !sv_eq(str_view(workspace_file), from_path)) {
        void *doc = load(index, workspace_file);
        if (defines(index, doc, name)) found = doc;
    }
    if (!found) {
        StrList dirs = fortran_index_search_dirs(index, from_path);
        for (size_t i = 0; i < dirs.len && !found; ++i) {
            StrList files = fortran_module_directory_files(str_view(&dirs.items[i]));
            for (size_t j = 0; j < files.len && !found; ++j) {
                const Str *path = &files.items[j];
                if (sv_eq(str_view(path), from_path) || !has_name(modules_of_file(index, path), name)) continue;
                void *doc = load(index, path);
                if (defines(index, doc, name)) found = doc;
            }
            strlist_free(&files);
        }
        strlist_free(&dirs);
    }
    str_free(&lower);
    return found;
}

static void add_names(StrMap *seen, const StrList *names) {
    for (size_t i = 0; i < names->len; ++i) strmap_put(seen, str_view(&names->items[i]), NULL);
}

StrList fortran_index_names(FortranIndex *index, StrView from_path) {
    StrMap seen;
    strmap_init(&seen, sizeof(bool));
    for (size_t i = 0; i < strmap_len(&index->workspace); ++i) {
        strmap_put(&seen, strmap_key_at(&index->workspace, i), NULL);
    }
    for (size_t i = 0; i < strmap_len(&index->open); ++i) {
        void **slot = strmap_value_at(&index->open, i);
        if (!*slot) continue;
        StrList names = index->ops.document_modules(*slot);
        add_names(&seen, &names);
        strlist_free(&names);
    }
    StrList dirs = fortran_index_search_dirs(index, from_path);
    for (size_t i = 0; i < dirs.len; ++i) {
        StrList files = fortran_module_directory_files(str_view(&dirs.items[i]));
        for (size_t j = 0; j < files.len; ++j) add_names(&seen, modules_of_file(index, &files.items[j]));
        strlist_free(&files);
    }
    strlist_free(&dirs);
    StrList names = STRLIST_INIT;
    for (size_t i = 0; i < strmap_len(&seen); ++i) strlist_push(&names, strmap_key_at(&seen, i));
    strmap_free(&seen);
    strlist_sort(&names);
    return names;
}

typedef struct ImportCheck {
    FortranIndex *index;
    StrView path;
} ImportCheck;

static bool import_stale(void *context, StrView module, const void *previous) {
    ImportCheck *check = context;
    const void *handle = fortran_index_find(check->index, module, check->path);
    const void *current = handle ? check->index->ops.document_identity(handle) : NULL;
    return current != previous || (current && fortran_index_stale(check->index, current));
}

bool fortran_index_stale(FortranIndex *index, const void *document) {
    ImportCheck check = {index, index->ops.document_path(document)};
    return index->ops.visit_imports(document, import_stale, &check);
}
