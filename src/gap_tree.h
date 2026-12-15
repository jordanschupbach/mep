#ifndef MEP_GAP_TREE_H
#define MEP_GAP_TREE_H

#include "base/array.h"
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum GapNodeKind {
#define GAP_NODE(name) GAP_NODE_##name,
#include "gap_node_kinds.def"
#undef GAP_NODE
} GapNodeKind;

typedef struct GapNode {
    GapNodeKind kind;
    int first, last, tok;
    ARRAY(int) kids;
    int split, qualifier;
    bool variadic, atomic;
} GapNode;

typedef struct GapTree {
    ARRAY(GapNode) nodes;
    ARRAY(int) top_exprs;
} GapTree;

const char *gap_node_name(GapNodeKind kind);
void gap_tree_free(GapTree *tree);
int gap_tree_add(GapTree *tree, GapNodeKind kind, int token, int cursor);
int gap_tree_close(GapTree *tree, int node, int cursor);
void gap_tree_append(GapTree *tree, int parent, int child);
void gap_tree_mark_expression(GapTree *tree, int node);
void gap_tree_truncate(GapTree *tree, size_t count);

#ifdef __cplusplus
}
#endif
#endif
