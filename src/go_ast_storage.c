#include "go_ast_storage.h"

#include <stdlib.h>

#include "base/mem.h"

typedef struct GoAstCleanup {
    struct GoAstCleanup *next;
    void *node;
    GoAstNodeDestroy destroy;
} GoAstCleanup;

struct GoAstStorage {
    Arena arena;
    GoAstCleanup *cleanup;
    size_t count;
};

GoAstStorage *go_ast_storage_new(void) {
    GoAstStorage *storage = xcalloc(1, sizeof(*storage));
    arena_init(&storage->arena);
    return storage;
}

size_t go_ast_storage_count(const GoAstStorage *storage) {
    return storage ? storage->count : 0;
}

void *go_ast_storage_alloc(GoAstStorage *storage, size_t size) {
    return arena_alloc(&storage->arena, size);
}

void go_ast_storage_record(GoAstStorage *storage, void *node, GoAstNodeDestroy destroy) {
    ++storage->count;
    if (!destroy) return;
    GoAstCleanup *cleanup = arena_alloc(&storage->arena, sizeof(*cleanup));
    *cleanup = (GoAstCleanup){storage->cleanup, node, destroy};
    storage->cleanup = cleanup;
}

void go_ast_storage_free(GoAstStorage *storage) {
    if (!storage) return;
    for (GoAstCleanup *cleanup = storage->cleanup; cleanup; cleanup = cleanup->next)
        cleanup->destroy(cleanup->node);
    arena_free(&storage->arena);
    free(storage);
}
