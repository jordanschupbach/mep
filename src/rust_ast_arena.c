#include "rust_ast_arena.h"

#include "base/mem.h"

#include <stdint.h>
#include <stdlib.h>

typedef struct RustAstCleanup {
    struct RustAstCleanup* next;
    void* object;
    RustAstDestroy destroy;
} RustAstCleanup;

struct RustAstArena {
    Arena storage;
    RustAstCleanup* cleanup;
};

void* rust_ast_arena_alloc(RustAstArena** arena, size_t size, size_t alignment) {
    if (!*arena) {
        *arena = xcalloc(1, sizeof(**arena));
        arena_init(&(*arena)->storage);
    }
    if (alignment <= _Alignof(max_align_t)) return arena_alloc(&(*arena)->storage, size);

    size_t mask = alignment - 1;
    if (size > SIZE_MAX - mask) abort();
    unsigned char* bytes = arena_alloc(&(*arena)->storage, size + mask);
    return bytes + ((alignment - ((uintptr_t)bytes & mask)) & mask);
}

void rust_ast_arena_register(RustAstArena* arena, void* object, RustAstDestroy destroy) {
    RustAstCleanup* cleanup = arena_alloc(&arena->storage, sizeof(*cleanup));
    *cleanup = (RustAstCleanup){arena->cleanup, object, destroy};
    arena->cleanup = cleanup;
}

void rust_ast_arena_free(RustAstArena* arena) {
    if (!arena) return;
    for (RustAstCleanup* cleanup = arena->cleanup; cleanup; cleanup = cleanup->next)
        cleanup->destroy(cleanup->object);
    arena_free(&arena->storage);
    free(arena);
}
