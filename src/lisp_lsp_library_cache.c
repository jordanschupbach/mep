// File identity and short-lived directory scan caching for Lisp libraries.
#include "lisp_lsp_library_cache.h"

#include <stdlib.h>
#include <string.h>

#include "base/fs.h"
#include "base/map.h"
#include "base/mem.h"
#include "base/thread.h"
#include "lisp_lsp_library_scan.h"

bool lisp_lib_file_stamp(const char *path, LispLibFileStamp *stamp) {
    LispLibFileStamp found;
    if (!fs_is_file(path) || !fs_mtime_ns(path, &found.mtime_ns) || !fs_file_size(path, &found.bytes)) return false;
    *stamp = found;
    return true;
}

bool lisp_lib_file_stamp_eq(LispLibFileStamp a, LispLibFileStamp b) {
    return a.mtime_ns == b.mtime_ns && a.bytes == b.bytes;
}

typedef struct CachedScan {
    int64_t when;
    StrList paths;
} CachedScan;

static Once cache_once = ONCE_INIT;
static Mutex scan_mutex;
static StrMap scans;

static void init_scan_cache(void) {
    mutex_init(&scan_mutex);
    strmap_init(&scans, sizeof(CachedScan));
}

static StrList copy_strings(const StrList *paths) {
    StrList result = {0};
    for (size_t i = 0; i < paths->len; ++i) strlist_push(&result, str_view(&paths->items[i]));
    return result;
}

StrList lisp_lib_cached_asds(StrView root, int depth, bool skip_dirs, int ttl_seconds,
                            LispLibNormalizePath normalize) {
    once_run(&cache_once, init_scan_cache);
    Str key = str_from(root);
    str_appendf(&key, "|%d%c", depth, skip_dirs ? 's' : 'a');
    StrView name = str_view(&key);

    mutex_lock(&scan_mutex);
    const CachedScan *cached = strmap_get(&scans, name);
    int64_t ttl = (int64_t)ttl_seconds * INT64_C(1000000000);
    if (cached && time_monotonic_ns() - cached->when < ttl) {
        StrList paths = copy_strings(&cached->paths);
        mutex_unlock(&scan_mutex);
        str_free(&key);
        return paths;
    }
    mutex_unlock(&scan_mutex);

    size_t budget = 40000;
    StrList paths = lisp_lib_scan_asds(root, depth, &budget, skip_dirs);
    for (size_t i = 0; i < paths.len; ++i) {
        Str normalized = normalize(str_view(&paths.items[i]));
        str_free(&paths.items[i]);
        paths.items[i] = normalized;
    }

    mutex_lock(&scan_mutex);
    CachedScan *slot = strmap_put(&scans, name, NULL);
    strlist_free(&slot->paths);
    *slot = (CachedScan){time_monotonic_ns(), copy_strings(&paths)};
    mutex_unlock(&scan_mutex);
    str_free(&key);
    return paths;
}

struct LispLibCachedIndex {
    LispLibFileStamp stamp;
    AtomicInt refs;
    void *value;
    LispLibIndexFree free_value;
};

typedef struct CachedView {
    LispLibCachedIndex *entry;
    const void **files;
    size_t count;
} CachedView;

static Once index_once = ONCE_INIT;
static Mutex index_mutex;
static StrMap indexes[2];
static StrMap views;

static void init_index_cache(void) {
    mutex_init(&index_mutex);
    strmap_init(&indexes[LISP_LIB_SOURCE_INDEX], sizeof(LispLibCachedIndex *));
    strmap_init(&indexes[LISP_LIB_SYSTEM_INDEX], sizeof(LispLibCachedIndex *));
    strmap_init(&views, sizeof(CachedView));
}

LispLibCachedIndex *lisp_lib_index_cache_get(LispLibIndexKind kind, StrView path, LispLibFileStamp stamp) {
    once_run(&index_once, init_index_cache);
    mutex_lock(&index_mutex);
    LispLibCachedIndex *const *slot = strmap_get(&indexes[kind], path);
    LispLibCachedIndex *entry = slot ? *slot : NULL;
    if (entry && lisp_lib_file_stamp_eq(entry->stamp, stamp)) atomic_int_add(&entry->refs, 1);
    else entry = NULL;
    mutex_unlock(&index_mutex);
    return entry;
}

static LispLibCachedIndex *new_cached_index(void *value, LispLibIndexFree free_value) {
    LispLibCachedIndex *entry = xcalloc(1, sizeof(*entry));
    entry->value = value;
    entry->free_value = free_value;
    atomic_int_store(&entry->refs, 1);
    return entry;
}

static void store_index(LispLibIndexKind kind, StrView path, LispLibCachedIndex *entry) {
    once_run(&index_once, init_index_cache);
    mutex_lock(&index_mutex);
    LispLibCachedIndex **slot = strmap_put(&indexes[kind], path, NULL);
    LispLibCachedIndex *old = *slot;
    *slot = entry;
    mutex_unlock(&index_mutex);
    lisp_lib_cached_index_release(old);
}

void lisp_lib_index_cache_put(LispLibIndexKind kind, StrView path, LispLibFileStamp stamp,
                              void *value, LispLibIndexFree free_value) {
    LispLibCachedIndex *entry = new_cached_index(value, free_value);
    entry->stamp = stamp;
    store_index(kind, path, entry);
}

const void *lisp_lib_cached_index_value(const LispLibCachedIndex *entry) {
    return entry ? entry->value : NULL;
}

void lisp_lib_cached_index_release(LispLibCachedIndex *entry) {
    if (!entry || atomic_int_add(&entry->refs, -1) != 1) return;
    entry->free_value(entry->value);
    free(entry);
}

typedef ARRAY(StrView) TextLines;

static TextLines split_lines(StrView text) {
    TextLines lines = {0};
    StrView line;
    while (sv_split_next(&text, '\n', &line)) {
        if (line.len && line.ptr[line.len - 1] == '\r') --line.len;
        array_push(&lines, line);
    }
    return lines;
}

static void free_source(void *value) {
    LispLibIndexedSource *file = value;
    str_free(&file->path);
    str_free(&file->system);
    lisp_lib_source_free(&file->source);
    free(file);
}

LispLibCachedIndex *lisp_lib_cached_source(StrView path, StrView system) {
    const size_t max_bytes = 64u << 20;
    Str filename = str_from(path);
    LispLibFileStamp stamp;
    if (!lisp_lib_file_stamp(str_cstr(&filename), &stamp) || stamp.bytes > max_bytes) {
        str_free(&filename);
        return NULL;
    }
    LispLibCachedIndex *cached = lisp_lib_index_cache_get(LISP_LIB_SOURCE_INDEX, path, stamp);
    if (cached) {
        str_free(&filename);
        return cached;
    }

    Str text = {0};
    if (!fs_read_file_limit(str_cstr(&filename), &text, max_bytes)) {
        str_free(&text);
        str_free(&filename);
        return NULL;
    }
    TextLines lines = split_lines(str_view(&text));
    LispLibIndexedSource *file = xcalloc(1, sizeof(*file));
    *file = (LispLibIndexedSource){filename, str_from(system), lisp_lib_index_source(lines.items, lines.len)};
    array_free(&lines);
    str_free(&text);

    LispLibCachedIndex *entry = new_cached_index(file, free_source);
    entry->stamp = stamp;
    // The cache and the caller each own one reference.
    atomic_int_store(&entry->refs, 2);
    store_index(LISP_LIB_SOURCE_INDEX, path, entry);
    return entry;
}

static void free_systems(void *value) {
    lisp_lib_asd_free(value);
    free(value);
}

static LispAsdSystems copy_systems(const LispAsdSystems *systems) {
    LispAsdSystems copy = {0};
    array_reserve(&copy, systems->len);
    for (size_t i = 0; i < systems->len; ++i) {
        const LispAsdSystem *system = &systems->items[i];
        LispAsdSystem entry = {
            str_from(str_view(&system->name)),
            copy_strings(&system->files),
            copy_strings(&system->depends_on),
        };
        array_push(&copy, entry);
    }
    return copy;
}

LispAsdSystems lisp_lib_cached_systems(StrView path) {
    Str filename = str_from(path);
    LispLibFileStamp stamp;
    if (!lisp_lib_file_stamp(str_cstr(&filename), &stamp)) {
        str_free(&filename);
        return (LispAsdSystems){0};
    }
    LispLibCachedIndex *cached = lisp_lib_index_cache_get(LISP_LIB_SYSTEM_INDEX, path, stamp);
    if (cached) {
        LispAsdSystems copy = copy_systems(lisp_lib_cached_index_value(cached));
        lisp_lib_cached_index_release(cached);
        str_free(&filename);
        return copy;
    }

    LispAsdSystems *systems = xcalloc(1, sizeof(*systems));
    Str text = {0};
    if (fs_read_file(str_cstr(&filename), &text)) {
        TextLines lines = split_lines(str_view(&text));
        *systems = lisp_lib_parse_asd(lines.items, lines.len, path);
        array_free(&lines);
    }
    str_free(&text);
    str_free(&filename);
    LispAsdSystems copy = copy_systems(systems);
    lisp_lib_index_cache_put(LISP_LIB_SYSTEM_INDEX, path, stamp, systems, free_systems);
    return copy;
}

static bool files_match(const CachedView *cached, const void *const *files, size_t count) {
    if (cached->count != count) return false;
    for (size_t i = 0; i < count; ++i)
        if (cached->files[i] != files[i]) return false;
    return true;
}

LispLibCachedIndex *lisp_lib_view_cache_get(StrView directory, const void *const *files, size_t count) {
    once_run(&index_once, init_index_cache);
    mutex_lock(&index_mutex);
    const CachedView *cached = strmap_get(&views, directory);
    LispLibCachedIndex *entry = NULL;
    if (cached && files_match(cached, files, count)) {
        entry = cached->entry;
        atomic_int_add(&entry->refs, 1);
    }
    mutex_unlock(&index_mutex);
    return entry;
}

static void free_cached_view(CachedView cached) {
    lisp_lib_cached_index_release(cached.entry);
    free(cached.files);
}

LispLibCachedIndex *lisp_lib_view_cache_put(StrView directory, const void *const *files, size_t count,
                                           void *value, LispLibIndexFree free_value) {
    CachedView current = {.entry = new_cached_index(value, free_value), .count = count};
    atomic_int_store(&current.entry->refs, 2);
    if (count) {
        current.files = xcalloc(count, sizeof(*current.files));
        memcpy(current.files, files, count * sizeof(*current.files));
    }

    once_run(&index_once, init_index_cache);
    StrMap retired = {0};
    mutex_lock(&index_mutex);
    if (strmap_len(&views) > 32) {
        retired = views;
        strmap_init(&views, sizeof(CachedView));
    }
    CachedView *slot = strmap_put(&views, directory, NULL);
    CachedView old = *slot;
    *slot = current;
    mutex_unlock(&index_mutex);

    free_cached_view(old);
    for (size_t i = 0; i < strmap_len(&retired); ++i)
        free_cached_view(*(const CachedView *)strmap_value_at(&retired, i));
    strmap_free(&retired);
    return current.entry;
}
