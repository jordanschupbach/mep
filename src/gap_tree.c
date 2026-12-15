#include "gap_tree.h"

const char *gap_node_name(GapNodeKind kind) {
    static const char *const names[] = {
#define GAP_NODE(name) #name,
#include "gap_node_kinds.def"
#undef GAP_NODE
    };
    size_t index = (size_t)kind;
    return index < sizeof names / sizeof names[0] ? names[index] : "?";
}

void gap_tree_truncate(GapTree *tree, size_t count) {
    while (tree->nodes.len > count) {
        size_t index = --tree->nodes.len;
        array_free(&tree->nodes.items[index].kids);
    }
    while (tree->top_exprs.len && (size_t)array_last(&tree->top_exprs) >= count) tree->top_exprs.len--;
}

void gap_tree_free(GapTree *tree) {
    gap_tree_truncate(tree, 0);
    array_free(&tree->nodes);
    array_free(&tree->top_exprs);
}

int gap_tree_add(GapTree *tree, GapNodeKind kind, int token, int cursor) {
    GapNode node = {.kind = kind, .first = token >= 0 ? token : cursor, .last = -1, .tok = token, .qualifier = -1};
    array_push(&tree->nodes, node);
    return (int)(tree->nodes.len - 1);
}

int gap_tree_close(GapTree *tree, int node, int cursor) {
    GapNode *record = &tree->nodes.items[node];
    record->last = record->first > cursor - 1 ? record->first : cursor - 1;
    return node;
}

void gap_tree_append(GapTree *tree, int parent, int child) {
    array_push(&tree->nodes.items[parent].kids, child);
}

void gap_tree_mark_expression(GapTree *tree, int node) {
    array_push(&tree->top_exprs, node);
}
