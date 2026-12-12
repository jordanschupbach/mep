#ifndef MEP_BASE_UMAP_H
#define MEP_BASE_UMAP_H

// UMap: a string -> string hash map that iterates in exactly the order
// libstdc++'s std::unordered_map<std::string, std::string> does (64-bit).
//
// Ports of code whose output depends on that order -- an HTML element's
// attributes serialized in map order, CSS declarations applied in map
// order -- use it to stay byte-identical with their C++ originals. It
// keeps libstdc++'s structure, not just its hash: one singly linked list
// of nodes, buckets that point at the node *before* their first node,
// insertion at the front of a bucket (or of the whole list when the
// bucket is empty), std::_Hash_bytes, the prime rehash policy (13 buckets
// on first insert, then at least doubling), and a cached hash per node.
// Copies keep the source's bucket count and order, as the C++ copy did;
// clear() keeps the bucket count. Nodes never move, so a value pointer
// stays valid until its key is erased.
//
// An all-zero UMap is a valid empty map (UMAP_INIT). The struct holds no
// pointer into itself, so it may be moved with memcpy.

#include <stdbool.h>
#include <stddef.h>

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct UMapNode {
    struct UMapNode *next;
    Str key;
    Str value;
    size_t hash;
} UMapNode;

typedef struct UMap {
    UMapNode *before_begin;  // heap sentinel; its `next` is the first node (NULL until first insert)
    UMapNode **buckets;      // NULL, or the node before the bucket's first node
    size_t bucket_count;     // 0 means libstdc++'s single initial bucket
    size_t size;
    size_t next_resize;
} UMap;

#define UMAP_INIT {NULL, NULL, 0, 0, 0}

/** @brief std::hash<std::string> as libstdc++ computes it (std::_Hash_bytes, seed 0xc70f6907). */
size_t umap_hash_bytes(const void *ptr, size_t len);

void umap_init(UMap *m);
void umap_free(UMap *m);
/** @brief Removes every entry, keeping the bucket count (as std::unordered_map::clear does). */
void umap_clear(UMap *m);
/** @brief Makes `dst` (initialised) an exact copy of `src`: same entries, order, bucket count. */
void umap_assign(UMap *dst, const UMap *src);
/** @brief Moves `src`'s contents into `dst` (freeing what `dst` held); `src` is left empty. */
void umap_move(UMap *dst, UMap *src);

/** @brief The node holding `key`, or NULL. */
UMapNode *umap_find(const UMap *m, StrView key);
/** @brief The value for `key`, or NULL. */
Str *umap_get(const UMap *m, StrView key);
static inline bool umap_has(const UMap *m, StrView key) { return umap_find(m, key) != NULL; }
/** @brief The value for `key`, or the empty view. */
StrView umap_get_view(const UMap *m, StrView key);
/** @brief operator[]: the value for `key`, inserted empty if new (`*added` says which, if non-NULL). */
Str *umap_put(UMap *m, StrView key, bool *added);
/** @brief Sets `key` to `value` (inserting or overwriting). */
void umap_set(UMap *m, StrView key, StrView value);
/** @brief emplace/insert: adds `key` = `value` only if `key` is absent; true when added. */
bool umap_insert(UMap *m, StrView key, StrView value);
/** @brief Removes `key`; false if it was absent. */
bool umap_erase(UMap *m, StrView key);
/** @brief Removes `node` (which must be in `m`) and returns the node after it, as erase(iterator) does. */
UMapNode *umap_erase_node(UMap *m, UMapNode *node);

/** @brief The first node in iteration order (NULL when empty); continue with node->next. */
static inline UMapNode *umap_first(const UMap *m) { return m->before_begin ? m->before_begin->next : NULL; }

#ifdef __cplusplus
}
#endif

#endif  // MEP_BASE_UMAP_H
