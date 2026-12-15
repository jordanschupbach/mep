#include "base/tls.h"
#include "csharp_syntax_arena.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

struct CsSyntaxArenaBlock {
    CsSyntaxArenaBlock* previous;
    unsigned char bytes[];
};

MEP_TLS_DEFINE(static, void*, current_arena)
#ifdef __TINYC__
#define current_arena (*current_arena_slot())
#endif
enum { cs_arena_block_size = 64 * 1024 };

static size_t alignment_padding(const void* address, size_t alignment) {
    return (alignment - (uintptr_t)address % alignment) % alignment;
}

void* cs_syntax_arena_alloc(CsSyntaxArena* arena, size_t bytes, size_t alignment) {
    if (!alignment) return NULL;
    size_t pad = alignment_padding(arena->cursor, alignment);
    if (!arena->cursor || pad > arena->remaining || bytes > arena->remaining - pad) {
        if (bytes > SIZE_MAX - (alignment - 1)) return NULL;
        size_t size = bytes + alignment - 1;
        if (size < cs_arena_block_size) size = cs_arena_block_size;
        if (size > SIZE_MAX - sizeof(CsSyntaxArenaBlock)) return NULL;
        CsSyntaxArenaBlock* block = malloc(sizeof(*block) + size);
        if (!block) return NULL;
        block->previous = arena->blocks;
        arena->blocks = block;
        arena->cursor = block->bytes;
        arena->remaining = size;
        pad = alignment_padding(arena->cursor, alignment);
    }
    unsigned char* result = arena->cursor + pad;
    arena->cursor = result + bytes;
    arena->remaining -= pad + bytes;
    return result;
}

CsSyntaxBuilder* cs_syntax_arena_new_builder(CsSyntaxArena* arena) {
    CsSyntaxBuilder* builder = cs_syntax_arena_alloc(arena, sizeof(*builder), _Alignof(CsSyntaxBuilder));
    if (!builder) return NULL;
    *builder = (CsSyntaxBuilder){.previous = arena->builders};
    arena->builders = builder;
    return builder;
}

void* cs_syntax_builder_append(CsSyntaxBuilder* builder, size_t element_size) {
    if (!element_size) return NULL;
    if (builder->count == builder->capacity) {
        const size_t limit = SIZE_MAX / element_size;
        if (builder->capacity >= limit) return NULL;
        size_t capacity = builder->capacity ? builder->capacity : 4;
        if (builder->capacity && capacity <= limit / 2) capacity *= 2;
        else if (builder->capacity) capacity = limit;
        if (capacity > limit) capacity = limit;
        void* data = realloc(builder->data, capacity * element_size);
        if (!data) return NULL;
        builder->data = data;
        builder->capacity = capacity;
    }
    return (unsigned char*)builder->data + builder->count++ * element_size;
}

CsSyntaxBuilder* cs_syntax_pool_acquire(CsSyntaxBuilderPool* pool) {
    CsSyntaxBuilder* builder = pool->available;
    if (builder) {
        pool->available = builder->pool_next;
        builder->pool_next = NULL;
        builder->count = 0;
    }
    return builder;
}

void cs_syntax_pool_release(CsSyntaxBuilderPool* pool, CsSyntaxBuilder* builder) {
    if (!builder) return;
    builder->count = 0;
    builder->pool_next = pool->available;
    pool->available = builder;
}

void* cs_syntax_arena_copy(CsSyntaxArena* arena, const void* source, size_t count,
                           size_t element_size, size_t alignment) {
    if (!count || !element_size || count > SIZE_MAX / element_size) return NULL;
    const size_t bytes = count * element_size;
    void* copy = cs_syntax_arena_alloc(arena, bytes, alignment);
    if (copy) memcpy(copy, source, bytes);
    return copy;
}

void cs_syntax_arena_free(CsSyntaxArena* arena) {
    for (CsSyntaxBuilder* builder = arena->builders; builder; builder = builder->previous) free(builder->data);
    CsSyntaxArenaBlock* block = arena->blocks;
    while (block) {
        CsSyntaxArenaBlock* previous = block->previous;
        free(block);
        block = previous;
    }
    *arena = (CsSyntaxArena){0};
}

void* cs_syntax_current_arena(void) {
    return current_arena;
}

void* cs_syntax_swap_arena(void* arena) {
    void* previous = current_arena;
    current_arena = arena;
    return previous;
}
