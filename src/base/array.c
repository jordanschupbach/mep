#include "base/array.h"

#include "base/mem.h"

void *array_grow_(void *items, size_t *cap, size_t need, size_t elem) {
    if (need <= *cap && items) return items;
    if (need <= *cap) need = *cap;  // items NULL with a stale cap: reallocate it
    size_t grown = *cap ? *cap * 2 : 8;
    if (grown < need) grown = need;
    items = xrealloc(items, xmul(grown, elem));
    *cap = grown;
    return items;
}
