#ifndef MEP_BASE_ARENA_ARRAY_H
#define MEP_BASE_ARENA_ARRAY_H
#include "array.h"
#include "mem.h"

// ARRAY storage for single-arena lifetimes. Never mix with array_push or
// array_free. Element addresses may change on growth, as with array_push.
static inline void *arena_array_grow(Arena *arena, void *items, size_t len, size_t *cap, size_t size) {
    *cap = len ? xmul(len, 2) : 4;
    void *p = arena_alloc(arena, xmul(*cap, size));
    if (len) memcpy(p, items, len * size);
    return p;
}
#define arena_push(arena, list, value)                                                                                 \
    do {                                                                                                               \
        if ((list)->len == (list)->cap)                                                                                \
            (list)->items =                                                                                            \
                arena_array_grow((arena), (list)->items, (list)->len, &(list)->cap, sizeof(*(list)->items));           \
        (list)->items[(list)->len++] = (value);                                                                        \
    } while (0)
#endif
