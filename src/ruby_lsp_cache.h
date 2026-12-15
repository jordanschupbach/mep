#ifndef MEP_RUBY_LSP_CACHE_H
#define MEP_RUBY_LSP_CACHE_H

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

/* create returns an owned handle. copy transfers a retained reference to
 * the caller's result. destroy releases the cache's handle. */
typedef struct {
    void *(*create)(StrView text, StrView path);
    void (*copy)(void *result, const void *handle);
    void (*destroy)(void *handle);
} RubyIndexCacheOps;

void ruby_index_cached_file(const char *path, const RubyIndexCacheOps *ops, void *result);
void ruby_index_set_workspace(StrView root);
void ruby_index_set_load_override(const StrView *paths, size_t count, bool enabled);
StrList ruby_index_load_paths(StrView file, const StrView *extra, size_t extra_count);

#ifdef __cplusplus
}
#endif
#endif
