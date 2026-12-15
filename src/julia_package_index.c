#include "julia_package_index.h"

#include "base/array.h"
#include "base/fs.h"
#include "base/map.h"
#include "base/mem.h"
#include "base/sort.h"
#include "base/thread.h"
#include "julia_package_paths.h"

struct JuliaPackage {
    AtomicInt references;
    Arena strings;
    const char *name, *file, *doc;
    bool complete;
    ARRAY(JuliaPackageRow) rows;
    ARRAY(const JuliaPackageRow *) by_name;
    StrMap exports;
};

static const char *keep(JuliaPackage *package, StrView text) {
    return arena_strndup(&package->strings, text.ptr ? text.ptr : "", text.len);
}

JuliaPackage *julia_package_new(StrView name, StrView file) {
    JuliaPackage *package = xcalloc(1, sizeof(*package));
    atomic_int_store(&package->references, 1);
    arena_init(&package->strings);
    strmap_init(&package->exports, 0);
    package->name = keep(package, name);
    package->file = keep(package, file);
    package->doc = "";
    package->complete = true;
    return package;
}

static AtomicInt *references(const JuliaPackage *package) {
    return &((JuliaPackage *)package)->references;
}

void julia_package_release(const JuliaPackage *package) {
    if (!package || atomic_int_add(references(package), -1) != 1) return;
    JuliaPackage *owned = (JuliaPackage *)package;
    strmap_free(&owned->exports);
    array_free(&owned->by_name);
    array_free(&owned->rows);
    arena_free(&owned->strings);
    free(owned);
}

void julia_package_set_doc(JuliaPackage *package, StrView doc) { package->doc = keep(package, doc); }

void julia_package_set_complete(JuliaPackage *package, bool complete) { package->complete = complete; }

void julia_package_export(JuliaPackage *package, StrView name) { strmap_put(&package->exports, name, NULL); }

void julia_package_add_row(JuliaPackage *package, StrView name, StrView kind, StrView signature, StrView doc,
                            bool extends_base, bool has_location, int line, int col) {
    JuliaPackageRow row = {
        .api = {package->name, keep(package, name), keep(package, kind), keep(package, signature), keep(package, doc)},
        .exported = strmap_has(&package->exports, name),
        .extends_base = extends_base,
        .has_location = has_location,
        .line = line,
        .col = col,
    };
    array_push(&package->rows, row);
}

static int compare_rows(const void *a, const void *b, void *context) {
    (void)context;
    const JuliaPackageRow *x = *(const JuliaPackageRow *const *)a;
    const JuliaPackageRow *y = *(const JuliaPackageRow *const *)b;
    return sv_cmp(sv_from_cstr(x->api.name), sv_from_cstr(y->api.name));
}

void julia_package_finish(JuliaPackage *package) {
    array_resize(&package->by_name, package->rows.len);
    for (size_t i = 0; i < package->rows.len; ++i) package->by_name.items[i] = &package->rows.items[i];
    sort_stable(package->by_name.items, package->by_name.len, sizeof(*package->by_name.items), compare_rows, NULL);
    strmap_free(&package->exports);
}

const char *julia_package_name(const JuliaPackage *package) { return package->name; }
const char *julia_package_file(const JuliaPackage *package) { return package->file; }
const char *julia_package_doc(const JuliaPackage *package) { return package->doc; }
bool julia_package_complete(const JuliaPackage *package) { return package->complete; }

const JuliaPackageRow *julia_package_rows(const JuliaPackage *package, size_t *count) {
    *count = package->rows.len;
    return package->rows.items;
}

const JuliaPackageRow *const *julia_package_named_rows(const JuliaPackage *package, StrView name, size_t *count) {
    const JuliaPackageRow *const *rows = package->by_name.items;
    size_t lo = 0, hi = package->by_name.len;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (sv_cmp(sv_from_cstr(rows[mid]->api.name), name) < 0) lo = mid + 1;
        else hi = mid;
    }
    size_t end = lo;
    while (end < package->by_name.len && sv_eq_cstr(name, rows[end]->api.name)) ++end;
    *count = end - lo;
    return *count ? rows + lo : NULL;
}

typedef struct CachedPackage {
    int64_t mtime_ns;
    uint64_t size;
    JuliaPackage *package;
} CachedPackage;

static Once cache_once = ONCE_INIT;
static Mutex cache_mutex;
static StrMap cache;
static StrList load_path;
static bool override_load_path;

static void init_cache(void) {
    mutex_init(&cache_mutex);
    strmap_init(&cache, sizeof(CachedPackage));
}

const JuliaPackage *julia_package_find(StrView name, StrView from, JuliaPackageBuild build, void *context) {
    if (!name.len || sv_find_char(name, '.', 0) != SV_NPOS) return NULL;
    once_run(&cache_once, init_cache);
    mutex_lock(&cache_mutex);
    ARRAY(StrView) paths = {0};
    for (size_t i = 0; i < load_path.len; ++i) array_push(&paths, str_view(&load_path.items[i]));
    Str file = julia_package_locate(name, from, paths.items, paths.len, override_load_path);
    array_free(&paths);
    JuliaPackage *result = NULL;
    if (file.len) {
        int64_t stamp = 0;
        uint64_t size = 0;
        bool cacheable = fs_mtime_ns(str_cstr(&file), &stamp) && fs_file_size(str_cstr(&file), &size);
        CachedPackage *entry = strmap_get(&cache, str_view(&file));
        if (cacheable && entry && entry->mtime_ns == stamp && entry->size == size) {
            result = entry->package;
            atomic_int_add(&result->references, 1);
        } else {
            result = build(context, name, str_cstr(&file));
            if (result && cacheable) {
                entry = strmap_put(&cache, str_view(&file), NULL);
                julia_package_release(entry->package);
                atomic_int_add(&result->references, 1);
                *entry = (CachedPackage){stamp, size, result};
            }
        }
    }
    str_free(&file);
    mutex_unlock(&cache_mutex);
    return result;
}

void julia_package_set_load_path(const StrView *entries, size_t count, bool override_path) {
    once_run(&cache_once, init_cache);
    mutex_lock(&cache_mutex);
    strlist_free(&load_path);
    override_load_path = override_path;
    for (size_t i = 0; i < count; ++i) strlist_push(&load_path, entries[i]);
    for (size_t i = 0; i < strmap_len(&cache); ++i) {
        const CachedPackage *entry = strmap_value_at(&cache, i);
        julia_package_release(entry->package);
    }
    strmap_clear(&cache);
    mutex_unlock(&cache_mutex);
}
