#include "ruby_lsp_cache.h"

#include "base/array.h"
#include "base/fs.h"
#include "base/map.h"
#include "base/thread.h"
#include "ruby_lsp_paths.h"

#include <stdlib.h>

enum { MAX_FILE_BYTES = 64 * 1024 * 1024 };

typedef struct {
    int64_t mtime;
    uint64_t size;
} FileStamp;

typedef struct {
    FileStamp stamp;
    void *handle;
    void (*destroy)(void *handle);
} CacheEntry;

static struct {
    Mutex lock;
    StrMap entries;
    size_t generation;
    Str workspace;
    StrList override;
    bool has_override;
} cache;

static Once once = ONCE_INIT;

static void clear_entries(void) {
    for (size_t i = 0; i < strmap_len(&cache.entries); ++i) {
        CacheEntry *entry = strmap_value_at(&cache.entries, i);
        entry->destroy(entry->handle);
    }
    strmap_clear(&cache.entries);
}

static void shutdown_cache(void) {
    clear_entries();
    strmap_free(&cache.entries);
    str_free(&cache.workspace);
    strlist_free(&cache.override);
    mutex_destroy(&cache.lock);
}

static void init(void) {
    mutex_init(&cache.lock);
    strmap_init(&cache.entries, sizeof(CacheEntry));
    atexit(shutdown_cache);
}

static bool file_stamp(const char *path, FileStamp *stamp) {
    return fs_file_size(path, &stamp->size) && stamp->size <= MAX_FILE_BYTES && fs_mtime_ns(path, &stamp->mtime);
}

static bool same_stamp(FileStamp a, FileStamp b) {
    return a.mtime == b.mtime && a.size == b.size;
}

void ruby_index_cached_file(const char *path, const RubyIndexCacheOps *ops, void *result) {
    FileStamp stamp;
    if (!file_stamp(path, &stamp)) return;
    StrView key = sv_from_cstr(path);
    once_run(&once, init);

    mutex_lock(&cache.lock);
    CacheEntry *entry = strmap_get(&cache.entries, key);
    if (entry && same_stamp(entry->stamp, stamp)) {
        ops->copy(result, entry->handle);
        mutex_unlock(&cache.lock);
        return;
    }
    size_t generation = cache.generation;
    mutex_unlock(&cache.lock);

    Str text = {0};
    if (!fs_read_file_limit(path, &text, MAX_FILE_BYTES)) {
        str_free(&text);
        return;
    }
    void *handle = ops->create(str_view(&text), key);
    str_free(&text);
    if (!handle) return;

    mutex_lock(&cache.lock);
    FileStamp current;
    if (cache.generation == generation && file_stamp(path, &current) && same_stamp(stamp, current)) {
        entry = strmap_get(&cache.entries, key);
        if (entry && same_stamp(entry->stamp, stamp)) {
            ops->copy(result, entry->handle);
        } else {
            if (entry) entry->destroy(entry->handle);
            else entry = strmap_put(&cache.entries, key, NULL);
            *entry = (CacheEntry){stamp, handle, ops->destroy};
            ops->copy(result, handle);
            handle = NULL;
        }
    } else {
        ops->copy(result, handle);
    }
    mutex_unlock(&cache.lock);
    if (handle) ops->destroy(handle);
}

void ruby_index_set_workspace(StrView root) {
    once_run(&once, init);
    mutex_lock(&cache.lock);
    str_set(&cache.workspace, root);
    mutex_unlock(&cache.lock);
}

void ruby_index_set_load_override(const StrView *paths, size_t count, bool enabled) {
    once_run(&once, init);
    mutex_lock(&cache.lock);
    strlist_free(&cache.override);
    for (size_t i = 0; i < count; ++i) strlist_push(&cache.override, paths[i]);
    cache.has_override = enabled;
    ++cache.generation;
    clear_entries();
    mutex_unlock(&cache.lock);
}

StrList ruby_index_load_paths(StrView file, const StrView *extra, size_t extra_count) {
    once_run(&once, init);
    mutex_lock(&cache.lock);
    Str workspace = str_from(str_view(&cache.workspace));
    StrList paths = {0};
    for (size_t i = 0; i < cache.override.len; ++i) strlist_push(&paths, str_view(&cache.override.items[i]));
    bool enabled = cache.has_override;
    mutex_unlock(&cache.lock);

    ARRAY(StrView) views = {0};
    for (size_t i = 0; i < paths.len; ++i) array_push(&views, str_view(&paths.items[i]));
    StrList result = ruby_lsp_load_paths(file, extra, extra_count, str_view(&workspace), views.items, views.len, enabled);
    array_free(&views);
    strlist_free(&paths);
    str_free(&workspace);
    return result;
}
