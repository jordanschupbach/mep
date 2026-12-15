#include "csharp_format_intervals.h"

#include <limits.h>
#include <stdlib.h>

struct CsFormatIntervalNode {
    CsTextSpan span;
    const void* value;
    CsFormatIntervalNode* left;
    CsFormatIntervalNode* right;
    int height;
    int max_end;
};

static int height(const CsFormatIntervalNode* node) { return node ? node->height : 0; }
static int max_end(const CsFormatIntervalNode* node) { return node ? node->max_end : 0; }

static void update(CsFormatIntervalNode* node) {
    const int left_height = height(node->left);
    const int right_height = height(node->right);
    node->height = 1 + (left_height > right_height ? left_height : right_height);
    node->max_end = node->span.end;
    if (max_end(node->left) > node->max_end) node->max_end = max_end(node->left);
    if (max_end(node->right) > node->max_end) node->max_end = max_end(node->right);
}

static int balance(const CsFormatIntervalNode* node) {
    return height(node->left) - height(node->right);
}

static CsFormatIntervalNode* rotate_right(CsFormatIntervalNode* node) {
    CsFormatIntervalNode* top = node->left;
    node->left = top->right;
    top->right = node;
    update(node);
    update(top);
    return top;
}

static CsFormatIntervalNode* rotate_left(CsFormatIntervalNode* node) {
    CsFormatIntervalNode* top = node->right;
    node->right = top->left;
    top->left = node;
    update(node);
    update(top);
    return top;
}

static CsFormatIntervalNode* insert(CsFormatIntervalNode* root, CsFormatIntervalNode* node) {
    if (!root) return node;
    if (node->span.start < root->span.start) root->left = insert(root->left, node);
    else root->right = insert(root->right, node);
    update(root);

    const int factor = balance(root);
    if (factor == -2) {
        if (balance(root->right) != -1) root->right = rotate_right(root->right);
        return rotate_left(root);
    }
    if (factor == 2) {
        if (balance(root->left) != 1) root->left = rotate_left(root->left);
        return rotate_right(root);
    }
    return root;
}

bool cs_format_interval_add(CsFormatIntervals* tree, CsTextSpan span, const void* value) {
    CsFormatIntervalNode* node = malloc(sizeof(*node));
    if (!node) return false;
    *node = (CsFormatIntervalNode){span, value, NULL, NULL, 1, span.end};
    tree->root = insert(tree->root, node);
    return true;
}

static void destroy(CsFormatIntervalNode* node) {
    if (!node) return;
    destroy(node->left);
    destroy(node->right);
    free(node);
}

void cs_format_intervals_destroy(CsFormatIntervals* tree) {
    destroy(tree->root);
    tree->root = NULL;
}

const void* cs_format_interval_containing(const CsFormatIntervals* tree, int start, int length, bool exclusive) {
    const CsFormatIntervalNode* result = NULL;
    if (!tree->root || max_end(tree->root) < start) return NULL;

    const int end = start + length;
    // The AVL height is less than twice the bit width of the number of nodes.
    const CsFormatIntervalNode* path[2 * sizeof(size_t) * CHAR_BIT + 1] = {tree->root};
    size_t depth = 1;
    while (depth) {
        const CsFormatIntervalNode* current = path[depth - 1];
        if (current->span.start <= start && current->right && end < max_end(current->right)) {
            path[depth++] = current->right;
            continue;
        }
        if (current->left && end <= max_end(current->left)) {
            path[depth++] = current->left;
            continue;
        }
        while (depth) {
            current = path[--depth];
            const CsTextSpan span = current->span;
            const bool contains = exclusive ? span.start < start && end < span.end :
                                  span.start <= start && (length == 0 ? end < span.end : end <= span.end);
            if (contains && (!result || (result->span.start <= span.start &&
                                        span.end - span.start < result->span.end - result->span.start)))
                result = current;
            if (!depth) break;
            const CsFormatIntervalNode* parent = path[depth - 1];
            if (parent->right == current && parent->left && end <= max_end(parent->left) &&
                (!result || parent->span.start == span.start)) {
                path[depth++] = parent->left;
                break;
            }
        }
    }
    return result ? result->value : NULL;
}

static bool has_span(const CsFormatIntervalNode* node, CsTextSpan span) {
    if (!node || node->max_end < span.end) return false;
    if (span.start < node->span.start) return has_span(node->left, span);
    if (span.start > node->span.start) return has_span(node->right, span);
    return span.end == node->span.end || has_span(node->left, span) || has_span(node->right, span);
}

bool cs_format_interval_has_span(const CsFormatIntervals* tree, CsTextSpan span) {
    return has_span(tree->root, span);
}

static bool intersects(const CsFormatIntervalNode* node, int start, int end) {
    if (!node || node->max_end < start) return false;
    if (start <= node->span.end && end >= node->span.start) return true;
    return intersects(node->left, start, end) ||
           (node->span.start <= end && intersects(node->right, start, end));
}

bool cs_format_interval_intersects(const CsFormatIntervals* tree, int start, int length) {
    return intersects(tree->root, start, start + length);
}

static void visit_in_order(const CsFormatIntervalNode* node, void* context, void (*visit)(void*, const void*)) {
    if (!node) return;
    visit_in_order(node->left, context, visit);
    visit(context, node->value);
    visit_in_order(node->right, context, visit);
}

void cs_format_intervals_in_order(const CsFormatIntervals* tree, void* context, void (*visit)(void*, const void*)) {
    visit_in_order(tree->root, context, visit);
}
