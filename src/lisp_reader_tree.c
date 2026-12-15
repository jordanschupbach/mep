#include "lisp_reader_tree.h"

int lisp_reader_tree_add_node(LispReaderTree *tree, LispReaderNodeKind kind, LispReaderRange range) {
    LispReaderNode node = {.kind = kind, .range = range, .parent = -1};
    array_push(&tree->nodes, node);
    return (int)(tree->nodes.len - 1);
}

void lisp_reader_tree_add_child(LispReaderTree *tree, int parent, int child) {
    if (child < 0) return;
    array_push(&tree->nodes.items[parent].kids, child);
    tree->nodes.items[child].parent = parent;
}

void lisp_reader_tree_add_root(LispReaderTree *tree, int node) {
    if (node >= 0) array_push(&tree->top, node);
}

void lisp_reader_tree_add_comment(LispReaderTree *tree, LispReaderRange range, StrView text, bool block) {
    LispReaderComment comment = {.range = range, .text = str_from(text), .block = block};
    array_push(&tree->comments, comment);
}

void lisp_reader_tree_add_error(LispReaderTree *tree, LispReaderRange range, StrView code, StrView message) {
    LispReaderError error = {.range = range, .code = str_from(code), .message = str_from(message)};
    array_push(&tree->errors, error);
}

void lisp_reader_tree_free(LispReaderTree *tree) {
    for (size_t i = 0; i < tree->nodes.len; ++i) {
        LispReaderNode *node = &tree->nodes.items[i];
        str_free(&node->text);
        str_free(&node->name);
        str_free(&node->package);
        array_free(&node->kids);
    }
    for (size_t i = 0; i < tree->comments.len; ++i) str_free(&tree->comments.items[i].text);
    for (size_t i = 0; i < tree->errors.len; ++i) {
        str_free(&tree->errors.items[i].code);
        str_free(&tree->errors.items[i].message);
    }
    array_free(&tree->nodes);
    array_free(&tree->top);
    array_free(&tree->comments);
    array_free(&tree->errors);
}
