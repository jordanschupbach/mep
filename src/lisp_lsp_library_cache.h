#ifndef MEP_LISP_LSP_LIBRARY_CACHE_H
#define MEP_LISP_LSP_LIBRARY_CACHE_H

#include "lisp_lsp_library_asd.h"
#include "lisp_lsp_library_discover.h"
#include "lisp_lsp_library_source.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct LispLibFileStamp {
    int64_t mtime_ns;
    uint64_t bytes;
} LispLibFileStamp;

bool lisp_lib_file_stamp(const char *path, LispLibFileStamp *stamp);
bool lisp_lib_file_stamp_eq(LispLibFileStamp a, LispLibFileStamp b);

/** @brief Scans and caches the paths by directory, depth, and skip policy.
 * The caller owns the returned list. The normalizer must be consistent
 * across calls and is used only when refreshing a cached scan.
 */
StrList lisp_lib_cached_asds(StrView root, int depth, bool skip_dirs, int ttl_seconds,
                            LispLibNormalizePath normalize);

/** @brief Returns an owned copy of the systems indexed for this ASDF file. */
LispAsdSystems lisp_lib_cached_systems(StrView path);

typedef enum LispLibIndexKind {
    LISP_LIB_SOURCE_INDEX,
    LISP_LIB_SYSTEM_INDEX,
} LispLibIndexKind;

typedef struct LispLibCachedIndex LispLibCachedIndex;
typedef void (*LispLibIndexFree)(void *value);

typedef struct LispLibIndexedSource {
    Str path;
    Str system;
    LispLibSource source;
} LispLibIndexedSource;

/** @brief Acquires a source snapshot. Its value is a LispLibIndexedSource. */
LispLibCachedIndex *lisp_lib_cached_source(StrView path, StrView system);

/** @brief Acquires the cached value if both path and stamp match. Release after use. */
LispLibCachedIndex *lisp_lib_index_cache_get(LispLibIndexKind kind, StrView path, LispLibFileStamp stamp);
/** @brief Takes ownership of value, replacing any older entry for the path. */
void lisp_lib_index_cache_put(LispLibIndexKind kind, StrView path, LispLibFileStamp stamp,
                              void *value, LispLibIndexFree free_value);
const void *lisp_lib_cached_index_value(const LispLibCachedIndex *entry);
void lisp_lib_cached_index_release(LispLibCachedIndex *entry);

/** @brief Acquires a merged view for this directory and ordered list of file identities. */
LispLibCachedIndex *lisp_lib_view_cache_get(StrView directory, const void *const *files, size_t count);
/** @brief Takes ownership of value, copies the file identities and returns an acquired entry. */
LispLibCachedIndex *lisp_lib_view_cache_put(StrView directory, const void *const *files, size_t count,
                                           void *value, LispLibIndexFree free_value);

#ifdef __cplusplus
}
#endif
#endif
