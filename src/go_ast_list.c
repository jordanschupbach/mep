#include "go_ast_list.h"

#include "base/array.h"
#include "base/mem.h"

void go_ast_list_reserve(GoAstList *list, size_t count, size_t element_size) {
    if (count <= list->cap) return;
    if (list->cap) {
        list->items = array_grow_(list->items, &list->cap, count, element_size);
    } else {
        // Most Go AST lists have just one or two items.
        list->items = xmalloc(xmul(count, element_size));
        list->cap = count;
    }
}

void go_ast_list_assign(GoAstList *list, const void *items, size_t count, size_t element_size) {
    go_ast_list_reserve(list, count, element_size);
    if (count) memmove(list->items, items, xmul(count, element_size));
    list->len = count;
}

void go_ast_list_free(GoAstList *list) {
    free(list->items);
    *list = (GoAstList){0};
}

void go_ast_list_push(GoAstList *list, const void *item, size_t element_size) {
    go_ast_list_reserve(list, list->len + 1, element_size);
    memcpy((char *)list->items + list->len * element_size, item, element_size);
    ++list->len;
}
