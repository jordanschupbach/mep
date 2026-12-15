#ifndef MEP_GO_AST_STORAGE_H
#define MEP_GO_AST_STORAGE_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct GoAstStorage GoAstStorage;
typedef void (*GoAstNodeDestroy)(void *node);

/** @brief Creates storage owned by the caller. */
GoAstStorage *go_ast_storage_new(void);
/** @brief Returns the count of constructed nodes, or zero for NULL storage. */
size_t go_ast_storage_count(const GoAstStorage *storage);
/** @brief Allocates aligned storage valid until the arena is released. */
void *go_ast_storage_alloc(GoAstStorage *storage, size_t size);
/** @brief Registers one constructed node. A plain C node can omit its destructor. */
void go_ast_storage_record(GoAstStorage *storage, void *node, GoAstNodeDestroy destroy);
/** @brief Destroys registered nodes and releases the arena. Accepts NULL. */
void go_ast_storage_free(GoAstStorage *storage);

#ifdef __cplusplus
}
#endif
#endif
