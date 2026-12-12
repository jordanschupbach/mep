#ifndef MEP_BASE_SORT_H
#define MEP_BASE_SORT_H

// Sorting and searching (C_MIGRATION_PLAN.md Stage 1): what std::sort,
// std::stable_sort and std::lower_bound were. qsort has no context
// argument and is not stable; this has both. Stable is a valid stand-in
// for std::sort too, whose order among equal elements was unspecified.

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/** @brief Compares two elements: <0, 0 or >0. `ctx` is passed through. */
typedef int (*SortCmp)(const void *a, const void *b, void *ctx);

/** @brief Sorts `n` elements of `size` bytes at `base`, keeping equal elements in order. */
void sort_stable(void *base, size_t n, size_t size, SortCmp cmp, void *ctx);

/**
 * @brief Sorts exactly as libstdc++'s std::sort does -- the same introsort
 * (median-of-three pivot, unguarded partition, heapsort past 2*log2(n)
 * levels, insertion sort below 16) -- so equal elements end up in the
 * same order. For ports whose output depends on that order (equal keys
 * whose payloads differ); sort_stable for everything else.
 */
void sort_like_std(void *base, size_t n, size_t size, SortCmp cmp, void *ctx);

/**
 * @brief Partially sorts as libstdc++'s std::nth_element does (the same
 * introselect): the element at `nth` is the one a full sort would put
 * there, and the rest are where that algorithm leaves them -- which
 * matters only when `cmp` is not a strict weak order (NaN keys).
 * Nothing happens when `nth >= n`.
 */
void nth_element_like_std(void *base, size_t n, size_t nth, size_t size, SortCmp cmp, void *ctx);

/**
 * @brief The first index whose element is not less than `key` (n if none),
 * in a range sorted by `cmp`; `cmp` is called as cmp(element, key, ctx).
 */
size_t sort_lower_bound(const void *base, size_t n, size_t size, const void *key, SortCmp cmp, void *ctx);
/** @brief The first index whose element is greater than `key` (n if none); cmp(element, key, ctx). */
size_t sort_upper_bound(const void *base, size_t n, size_t size, const void *key, SortCmp cmp, void *ctx);

#ifdef __cplusplus
}
#endif

#endif  // MEP_BASE_SORT_H
