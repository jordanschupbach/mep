#ifndef MEP_CSHARP_SYNTAX_ARENA_H
#define MEP_CSHARP_SYNTAX_ARENA_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct CsSyntaxArenaBlock CsSyntaxArenaBlock;
typedef struct CsSyntaxBuilder {
    struct CsSyntaxBuilder* previous;
    struct CsSyntaxBuilder* pool_next;
    void* data;
    size_t count;
    size_t capacity;
} CsSyntaxBuilder;
typedef struct {
    CsSyntaxArenaBlock* blocks;
    CsSyntaxBuilder* builders;
    unsigned char* cursor;
    size_t remaining;
} CsSyntaxArena;

/* A zero-initialized arena is empty. Allocation returns NULL on failure. */
void* cs_syntax_arena_alloc(CsSyntaxArena* arena, size_t bytes, size_t alignment);
void* cs_syntax_arena_copy(CsSyntaxArena* arena, const void* source, size_t count,
                           size_t element_size, size_t alignment);
void cs_syntax_arena_free(CsSyntaxArena* arena);
CsSyntaxBuilder* cs_syntax_arena_new_builder(CsSyntaxArena* arena);
/* Append an uninitialized slot. The caller supplies the same element size for every append. */
void* cs_syntax_builder_append(CsSyntaxBuilder* builder, size_t element_size);
typedef struct {
    CsSyntaxBuilder* available;
} CsSyntaxBuilderPool;

/* Builders remain owned by their arena. Each release must match one acquisition. */
CsSyntaxBuilder* cs_syntax_pool_acquire(CsSyntaxBuilderPool* pool);
void cs_syntax_pool_release(CsSyntaxBuilderPool* pool, CsSyntaxBuilder* builder);
void* cs_syntax_current_arena(void);
void* cs_syntax_swap_arena(void* arena);

#ifdef __cplusplus
}
#endif

#endif
