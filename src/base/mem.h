#ifndef MEP_BASE_MEM_H
#define MEP_BASE_MEM_H

// Allocation (C_MIGRATION_PLAN.md D5). mep does not try to recover from
// running out of memory -- the C++ it replaces let std::bad_alloc end the
// process -- so these abort instead of returning NULL, and no caller checks.
//
// An Arena is for allocate-many, free-all-at-once lifetimes: a parse tree,
// one LSP request, one frame's scratch. arena_free releases everything it
// handed out; nothing in it is freed individually.

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/** @brief malloc that aborts on failure; xmalloc(0) returns a unique non-NULL pointer. */
void *xmalloc(size_t size);
/** @brief calloc that aborts on failure (including count * size overflowing). */
void *xcalloc(size_t count, size_t size);
/** @brief realloc that aborts on failure; xrealloc(p, 0) frees p and returns a fresh minimal block. */
void *xrealloc(void *ptr, size_t size);
/** @brief A malloc'd copy of the NUL-terminated `s`. */
char *xstrdup(const char *s);
/** @brief A malloc'd, NUL-terminated copy of the first `n` bytes of `s` (which may contain NULs). */
char *xstrndup(const char *s, size_t n);
/** @brief `count * size`, aborting (with a message on stderr) if it would overflow. */
size_t xmul(size_t count, size_t size);

typedef struct ArenaBlock ArenaBlock;

typedef struct Arena {
    ArenaBlock *head;   // newest block, which allocations come from
    size_t block_size;  // size of the next ordinary block
} Arena;

/** @brief An empty arena; allocates nothing until first used. */
void arena_init(Arena *arena);
/** @brief Releases every block; the arena is empty (and reusable) afterwards. */
void arena_free(Arena *arena);
/** @brief `size` bytes, aligned for any type, valid until arena_free. Not zeroed. */
void *arena_alloc(Arena *arena, size_t size);
/** @brief Like arena_alloc, zero-filled. */
void *arena_calloc(Arena *arena, size_t count, size_t size);
/** @brief A NUL-terminated copy of the first `n` bytes of `s` in the arena. */
char *arena_strndup(Arena *arena, const char *s, size_t n);

#ifdef __cplusplus
}
#endif

#endif  // MEP_BASE_MEM_H
