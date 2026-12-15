// Ported from JuliaSyntax.jl 0.4.10 (MIT "Expat" licence, Copyright (c) 2021
// Julia Computing and contributors).

#include "julia_parse.h"

#include "base/sort.h"

typedef struct PostorderNode {
    JuliaGreenNode node;
    uint32_t child_begin, child_end;
} PostorderNode;

typedef ARRAY(PostorderNode) PostorderNodes;
typedef ARRAY(uint32_t) ChildIndices;

typedef struct StackEntry {
    uint32_t first_token, node;
} StackEntry;

typedef ARRAY(StackEntry) NodeStack;

static void push_node(PostorderNodes *nodes, NodeStack *stack, PostorderNode node, uint32_t first) {
    StackEntry entry = {first, (uint32_t)nodes->len};
    array_push(nodes, node);
    array_push(stack, entry);
}

typedef struct Frame {
    uint32_t postorder, preorder, next_child;
} Frame;

static void preorder(JuliaGreenTree *tree, const PostorderNodes *nodes, const ChildIndices *children,
                     uint32_t root) {
    ARRAY(Frame) work = {0};
    array_reserve(tree, nodes->len);
    Frame root_frame = {root, 0, nodes->items[root].child_begin};
    array_push(tree, nodes->items[root].node);
    array_push(&work, root_frame);
    while (work.len) {
        Frame *frame = &work.items[work.len - 1];
        if (frame->next_child < nodes->items[frame->postorder].child_end) {
            uint32_t child = children->items[frame->next_child++];
            Frame next = {child, (uint32_t)tree->len, nodes->items[child].child_begin};
            array_push(tree, nodes->items[child].node);
            array_push(&work, next);
        } else {
            tree->items[frame->preorder].end = (uint32_t)tree->len;
            --work.len;
        }
    }
    array_free(&work);
}

void julia_green_build(JuliaGreenTree *tree, const JuliaSyntaxToken *tokens, size_t token_count,
                       const JuliaTaggedRange *ranges, size_t range_count, JuliaKind tombstone, JuliaKind wrapper) {
    tree->len = 0;
    if (token_count == 0) return;

    PostorderNodes nodes = {0};
    ChildIndices children = {0};
    NodeStack stack = {0};
    array_reserve(&nodes, token_count + range_count);
    size_t token = 0, range = 0;
    for (;;) {
        size_t limit = range < range_count ? ranges[range].last_token : token_count;
        for (; token < limit; ++token) {
            const JuliaSyntaxToken *t = &tokens[token];
            if (t->kind == tombstone) continue;
            uint32_t first = tokens[token - 1].next_byte;
            PostorderNode leaf = {.node = {t->kind, t->flags, first - 1, t->next_byte - first, 0, true}};
            push_node(&nodes, &stack, leaf, (uint32_t)token + 1);
        }
        if (range == range_count) break;

        for (; range < range_count && ranges[range].last_token == limit; ++range) {
            const JuliaTaggedRange *r = &ranges[range];
            if (r->kind == tombstone) continue;
            size_t first_child = stack.len;
            while (first_child > 0 && r->first_token <= stack.items[first_child - 1].first_token)
                --first_child;
            uint32_t first = tokens[r->first_token - 2].next_byte;
            uint32_t last = tokens[r->last_token - 1].next_byte;
            uint32_t child_begin = (uint32_t)children.len;
            for (size_t i = first_child; i < stack.len; ++i)
                array_push(&children, stack.items[i].node);
            PostorderNode parent = {
                .node = {r->kind, r->flags, first - 1, last - first, 0, false},
                .child_begin = child_begin, .child_end = (uint32_t)children.len,
            };
            stack.len = first_child;
            push_node(&nodes, &stack, parent, r->first_token);
        }
    }

    uint32_t root;
    if (stack.len == 1) {
        root = stack.items[0].node;
    } else {
        uint32_t first = tokens[0].next_byte;
        uint32_t span = tokens[token_count - 1].next_byte - first;
        uint32_t child_begin = (uint32_t)children.len;
        for (size_t i = 0; i < stack.len; ++i) array_push(&children, stack.items[i].node);
        PostorderNode parent = {
            .node = {wrapper, 0, first - 1, span, 0, false},
            .child_begin = child_begin, .child_end = (uint32_t)children.len,
        };
        root = (uint32_t)nodes.len;
        array_push(&nodes, parent);
    }
    preorder(tree, &nodes, &children, root);
    array_free(&stack);
    array_free(&children);
    array_free(&nodes);
}

void julia_green_free(JuliaGreenTree *tree) { array_free(tree); }

uint32_t julia_green_children(const JuliaGreenNode *nodes, uint32_t index, uint32_t *children) {
    uint32_t count = 0;
    for (uint32_t child = index + 1; child < nodes[index].end; child = nodes[child].end) {
        if (children) children[count] = child;
        ++count;
    }
    return count;
}

void julia_diagnostics_add(JuliaDiagnostics *diags, int64_t first, int64_t last,
                           JuliaDiagnosticLevel level, StrView message) {
    JuliaDiagnostic diag = {first, last, level, str_from(message)};
    array_push(diags, diag);
}

void julia_diagnostics_truncate(JuliaDiagnostics *diags, size_t count) {
    while (diags->len > count) str_free(&diags->items[--diags->len].message);
}

static int compare_diagnostics(const void *a, const void *b, void *context) {
    (void)context;
    int64_t first = ((const JuliaDiagnostic *)a)->first_byte;
    int64_t second = ((const JuliaDiagnostic *)b)->first_byte;
    return (first > second) - (first < second);
}

void julia_diagnostics_sort(JuliaDiagnostics *diags) {
    sort_stable(diags->items, diags->len, sizeof(*diags->items), compare_diagnostics, NULL);
}

bool julia_diagnostics_any_error(const JuliaDiagnostics *diags) {
    for (size_t i = 0; i < diags->len; ++i)
        if (diags->items[i].level == JULIA_DIAG_ERROR) return true;
    return false;
}

void julia_diagnostics_free(JuliaDiagnostics *diags) {
    julia_diagnostics_truncate(diags, 0);
    array_free(diags);
}

void julia_parse_result_free(JuliaParseResult *result) {
    julia_green_free(&result->tree);
    julia_diagnostics_free(&result->diagnostics);
    result->depth_limited = false;
}
