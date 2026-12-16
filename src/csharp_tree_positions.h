#ifndef MEP_CSHARP_TREE_POSITIONS_H
#define MEP_CSHARP_TREE_POSITIONS_H

#include "csharp_syntax.h"

#include "csharp_text_span.h"
#include "csharp_source_index.h"

typedef struct CsPositionedNode CsPositionedNode;
typedef struct CsPositionedTrivia CsPositionedTrivia;

typedef struct CsPositionedChildren {
    const CsPositionedNode** items;
    size_t count;
} CsPositionedChildren;

typedef struct CsPositionedTriviaRange {
    const CsPositionedTrivia* items;
    size_t count;
} CsPositionedTriviaRange;

struct CsPositionedTrivia {
    const CsGreenNode* green;
    int position;
    const CsPositionedNode* token;
    const CsPositionedNode* structure;
};

struct CsPositionedNode {
    const CsGreenNode* green;
    const CsPositionedNode* parent;
    const CsPositionedTrivia* parent_trivia;
    int position;
    int index;
    CsPositionedChildren children;
    CsPositionedTriviaRange leading;
    CsPositionedTriviaRange trailing;
};

typedef struct {
    const CsGreenNode* green;
    int position;
    int index;
} CsTreePosition;

CsPositionedNode* cs_tree_build(const CsGreenNode* root, CsSyntaxArena* arena, CsSyntaxBuilder* tokens);

typedef struct {
    size_t first;
    size_t count;
} CsTreeFieldRange;

typedef struct {
    const CsGreenNode* green;
    const void* parent;
    size_t child_count;
    int position;
    int index;
} CsTreeNodeView;

typedef struct {
    CsTreeNodeView (*view)(const void* node);
    const void* (*child)(const void* node, size_t index);
} CsTreeReadOps;

CsSourceRange cs_tree_positioned_range(const CsSourceIndex* index, const CsPositionedNode* node);
CsTreeNodeView cs_tree_positioned_view(const void* node);
const void* cs_tree_positioned_child(const void* node, size_t index);
extern const CsTreeReadOps cs_tree_node_reader;
extern const CsTreeReadOps cs_tree_token_reader;

CsTreeFieldRange cs_tree_field_range(const CsGreenNode* green, unsigned field, size_t child_count);
const void* cs_tree_edge_token(const CsTreeReadOps* ops, const void* node, bool last);
const void* cs_tree_step_token(const CsTreeReadOps* ops, const void* node, int direction);
const void* cs_tree_find_token(const CsTreeReadOps* ops, const void* context, size_t count,
                               int position, bool on_left);

const void* cs_tree_edge_token_with_width(const CsTreeReadOps* ops, const void* node, bool last, bool include_empty);
const void* cs_tree_step_token_with_width(const CsTreeReadOps* ops, const void* node, int direction, bool include_empty);

typedef struct {
    const void* item;
    int position;
    int width;
} CsTreeTriviaView;

const void* cs_tree_find_trivia(const void* context, size_t count, int position,
                               CsTreeTriviaView (*view)(const void*, size_t));

#endif
