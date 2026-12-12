#include "base/mem.h"

#include <stdalign.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void out_of_memory(size_t size) {
    fprintf(stderr, "mep: out of memory (%zu bytes)\n", size);
    abort();
}

void *xmalloc(size_t size) {
    void *p = malloc(size ? size : 1);
    if (!p) out_of_memory(size);
    return p;
}

size_t xmul(size_t count, size_t size) {
    if (size != 0 && count > SIZE_MAX / size) {
        fprintf(stderr, "mep: allocation size overflow (%zu * %zu)\n", count, size);
        abort();
    }
    return count * size;
}

void *xcalloc(size_t count, size_t size) {
    size_t total = xmul(count, size);
    void *p = calloc(total ? count : 1, total ? size : 1);
    if (!p) out_of_memory(total);
    return p;
}

void *xrealloc(void *ptr, size_t size) {
    void *p = realloc(ptr, size ? size : 1);
    if (!p) out_of_memory(size);
    return p;
}

char *xstrndup(const char *s, size_t n) {
    char *p = (char *)xmalloc(n + 1);
    if (n) memcpy(p, s, n);
    p[n] = '\0';
    return p;
}

char *xstrdup(const char *s) { return xstrndup(s, strlen(s)); }

// --- Arena ------------------------------------------------------------------

struct ArenaBlock {
    ArenaBlock *next;
    size_t used, size;
    alignas(max_align_t) unsigned char data[];
};

enum { kArenaFirstBlock = 4096, kArenaMaxBlock = 1 << 20 };

void arena_init(Arena *arena) {
    arena->head = NULL;
    arena->block_size = kArenaFirstBlock;
}

void arena_free(Arena *arena) {
    ArenaBlock *b = arena->head;
    while (b) {
        ArenaBlock *next = b->next;
        free(b);
        b = next;
    }
    arena_init(arena);
}

static size_t align_up(size_t n) {
    const size_t a = alignof(max_align_t);
    return (n + a - 1) & ~(a - 1);
}

void *arena_alloc(Arena *arena, size_t size) {
    size = align_up(size ? size : 1);
    ArenaBlock *b = arena->head;
    if (!b || b->size - b->used < size) {
        // Blocks double up to a cap; a request bigger than the next block
        // gets a block of its own, sized exactly, so one huge allocation
        // does not make every later block huge.
        size_t want = arena->block_size;
        if (size > want) want = size;
        else if (arena->block_size < kArenaMaxBlock) arena->block_size *= 2;
        b = (ArenaBlock *)xmalloc(sizeof(ArenaBlock) + want);
        b->used = 0;
        b->size = want;
        b->next = arena->head;
        arena->head = b;
    }
    void *p = b->data + b->used;
    b->used += size;
    return p;
}

void *arena_calloc(Arena *arena, size_t count, size_t size) {
    size_t total = xmul(count, size);
    void *p = arena_alloc(arena, total);
    memset(p, 0, total);
    return p;
}

char *arena_strndup(Arena *arena, const char *s, size_t n) {
    char *p = (char *)arena_alloc(arena, n + 1);
    if (n) memcpy(p, s, n);
    p[n] = '\0';
    return p;
}
