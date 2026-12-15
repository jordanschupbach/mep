#include "python_nodes.h"

static void clear_children(PyNodeArray *children) {
    for (size_t i = 0; i < children->len; ++i) {
        python_node_free(children->items[i]);
    }
    array_free(children);
}

void python_node_free(PyNode *node) {
    if (!node) return;
    str_free(&node->name);
    str_free(&node->str_value);
    clear_children(&node->kids);
    clear_children(&node->targets);
    clear_children(&node->body);
    clear_children(&node->orelse);
    clear_children(&node->finalbody);
    clear_children(&node->handlers);
    clear_children(&node->decorators);
    clear_children(&node->params);
    free(node);
}

static void shift_position(PyPos *pos, int base_line, int base_col) {
    if (pos->line == 0) pos->col += base_col;
    pos->line += base_line;
}

void python_node_shift(PyNode *node, int base_line, int base_col) {
    if (!node) return;
    shift_position(&node->start, base_line, base_col);
    shift_position(&node->end, base_line, base_col);
    shift_position(&node->name_pos, base_line, base_col);
    PyNodeArray *groups[] = {
        &node->kids, &node->targets, &node->body, &node->orelse, &node->finalbody,
        &node->handlers, &node->decorators, &node->params,
    };
    for (size_t i = 0; i < sizeof(groups) / sizeof(groups[0]); ++i) {
        const PyNodeArray *children = groups[i];
        for (size_t j = 0; j < children->len; ++j) python_node_shift(children->items[j], base_line, base_col);
    }
}
