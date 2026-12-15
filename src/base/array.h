#ifndef MEP_BASE_ARRAY_H
#define MEP_BASE_ARRAY_H

// A typed growable array (C_MIGRATION_PLAN.md Stage 1): what std::vector
// was. The element type is a macro argument rather than inferred (D1: no
// `typeof`), so declare a named type once and use that:
//
//     typedef ARRAY(int) IntArray;
//     IntArray a = ARRAY_INIT;
//     array_push(&a, 42);
//     for (size_t i = 0; i < a.len; i++) use(a.items[i]);
//     array_free(&a);
//
// The macros take a pointer to the array and may evaluate it more than
// once, so pass a plain variable or field, not an expression with side
// effects. Element values are evaluated once. Growing may move `items`,
// so a pointer to an element is valid only until the next push.
//
// C only: the macros assign void* to T*, which C++ does not allow. C++
// code reaches these arrays' contents through `items`/`len` directly.

#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ARRAY(T)       \
    struct {           \
        T *items;      \
        size_t len;    \
        size_t cap;    \
    }

#define ARRAY_INIT {NULL, 0, 0}

/** @brief Implementation of array_reserve: `items` with room for `need` elements of `elem` bytes. */
void *array_grow_(void *items, size_t *cap, size_t need, size_t elem);

/** @brief Ensures room for `n` elements without further allocation. `n` may be
 *  evaluated more than once. The common case (room already there) is inline:
 *  an out-of-line call per push cost the hot meshing loops about 40% (the FEM
 *  mesher made 41 billion of them on one call). */
#define array_reserve(a, n)                                                                  \
    ((void)((n) <= (a)->cap && (a)->items                                                    \
                ? 0                                                                          \
                : ((a)->items = array_grow_((a)->items, &(a)->cap, (n), sizeof *(a)->items), 0)))
/** @brief Appends `v`. */
#define array_push(a, v) (array_reserve((a), (a)->len + 1), (a)->items[(a)->len++] = (v))
/** @brief Appends `n` zeroed elements and evaluates to a pointer to the first. */
#define array_push_zeroed(a, n)                                                        \
    (array_reserve((a), (a)->len + (n)),                                               \
     memset((a)->items + (a)->len, 0, (n) * sizeof *(a)->items), (a)->len += (n),       \
     (a)->items + (a)->len - (n))
/** @brief Removes and evaluates to the last element (the array must not be empty). */
#define array_pop(a) ((a)->items[--(a)->len])
/** @brief The last element, as an lvalue. */
#define array_last(a) ((a)->items[(a)->len - 1])
/** @brief Inserts `v` at index `i` (<= len), shifting the rest up. */
#define array_insert(a, i, v)                                                                       \
    (array_reserve((a), (a)->len + 1),                                                              \
     memmove((a)->items + (i) + 1, (a)->items + (i), ((a)->len - (i)) * sizeof *(a)->items),        \
     (a)->len++, (a)->items[(i)] = (v))
/** @brief Removes `n` elements from index `i`, shifting the rest down, keeping order. */
#define array_remove_n(a, i, n)                                                                     \
    (memmove((a)->items + (i), (a)->items + (i) + (n), ((a)->len - (i) - (n)) * sizeof *(a)->items), \
     (a)->len -= (n))
#define array_remove(a, i) array_remove_n((a), (i), 1)
/** @brief Removes index `i` by moving the last element into it (order not kept; O(1)). */
#define array_swap_remove(a, i) ((a)->items[(i)] = (a)->items[--(a)->len])
/** @brief Sets the length to `n`; new elements are zeroed. */
#define array_resize(a, n)                                                                          \
    (array_reserve((a), (n)),                                                                       \
     ((n) > (a)->len ? (void)memset((a)->items + (a)->len, 0, ((n) - (a)->len) * sizeof *(a)->items) \
                     : (void)0),                                                                    \
     (a)->len = (n))
#define array_clear(a) ((a)->len = 0)
/** @brief Frees the storage (not what elements point to) and leaves the array empty. */
#define array_free(a) (free((a)->items), (a)->items = NULL, (a)->len = 0, (a)->cap = 0)

#ifdef __cplusplus
}
#endif

#endif  // MEP_BASE_ARRAY_H
