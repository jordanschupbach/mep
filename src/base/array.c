#include "base/array.h"

#include "base/mem.h"

void *array_grow_(void *items, size_t *cap, size_t need, size_t elem) {
    if (need <= *cap && items) return items;
    if (need <= *cap) need = *cap;  // items NULL with a stale cap: reallocate it
    // The first allocation: 8 small elements, but no more than about 64
    // bytes of big ones (std::vector's 1, 2, 4 ... for those) -- a document
    // holds thousands of arrays of one or two structs.
    size_t first = elem ? 64 / elem : 8;
    if (first < 1) first = 1;
    if (first > 8) first = 8;
    size_t grown = *cap ? *cap * 2 : first;
    if (grown < need) grown = need;
    items = xrealloc(items, xmul(grown, elem));
    *cap = grown;
    return items;
}
