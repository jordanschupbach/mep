#ifndef MEP_GO_AST_LIST_H
#define MEP_GO_AST_LIST_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/** @brief Owned storage for a typed list of AST pointers. */
typedef struct GoAstList {
    void *items;
    size_t len, cap;
} GoAstList;

void go_ast_list_reserve(GoAstList *list, size_t count, size_t element_size);
/** @brief Replaces the list contents with a copy of the supplied items. */
void go_ast_list_assign(GoAstList *list, const void *items, size_t count, size_t element_size);
/** @brief Copies an item from storage outside the list. */
void go_ast_list_push(GoAstList *list, const void *item, size_t element_size);
void go_ast_list_free(GoAstList *list);

#ifdef __cplusplus
}
#endif
#endif
