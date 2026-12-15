#include "c_ast_node.h"

#include <stdlib.h>

void c_ast_type_clear(CType *type) {
    str_free(&type->spelling);
    str_free(&type->base);
    type->fields = (CAstTypeFields){0};
}

void c_ast_node_list_free(CAstNodeList *list) {
    for (size_t i = 0; i < list->len; i++) c_ast_node_free(list->items[i]);
    free(list->items);
    *list = (CAstNodeList){0};
}

void c_ast_node_list_move(CAstNodeList *destination, CAstNodeList *source) {
    if (destination == source) return;
    c_ast_node_list_free(destination);
    *destination = *source;
    *source = (CAstNodeList){0};
}

void c_ast_node_clear(CNode *node) {
    str_free(&node->name);
    str_free(&node->str_value);
    c_ast_type_clear(&node->type);
    c_ast_node_list_free(&node->kids);
    c_ast_node_list_free(&node->body);
    c_ast_node_list_free(&node->params);
    c_ast_node_list_free(&node->orelse);
}

void c_ast_node_free(CNode *node) {
    if (!node) return;
    c_ast_node_clear(node);
    free(node);
}
