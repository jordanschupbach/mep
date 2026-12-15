#ifndef RUST_AST_ARENA_H
#define RUST_AST_ARENA_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct RustAstArena RustAstArena;
typedef void (*RustAstDestroy)(void* object);

/* A null handle is empty. Allocation initializes it on first use. */
void* rust_ast_arena_alloc(RustAstArena** arena, size_t size, size_t alignment);
void rust_ast_arena_register(RustAstArena* arena, void* object, RustAstDestroy destroy);
void rust_ast_arena_free(RustAstArena* arena);

#ifdef __cplusplus
}
#endif

#endif
