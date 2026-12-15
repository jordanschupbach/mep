// The Kotlin PSI tree (kotlin_psi.h).
//
// Ported from the Kotlin compiler (JetBrains, Apache License 2.0),
// KtTokens.java, KtNodeTypes.java, version 2.4.10.
#include "kotlin_psi.h"

#include <inttypes.h>

void kt_node_init(KtNode *node) {
    *node = (KtNode){.type = KT_TYPE_NONE, .message = -1};
}

bool kt_node_is_leaf(const KtNode *node) {
    return kt_type_is_token(node->type);
}

bool kt_node_is_error(const KtNode *node) {
    return node->type == KT_TYPE_ERROR_ELEMENT;
}

bool kt_node_is_trivia(const KtNode *node) {
    return kt_type_is_trivia(node->type);
}

StrView kt_node_text(const KtNode *node) {
    if (!node->tree || node->end < node->start || node->end > node->tree->text.len)
        return (StrView){0};
    StrView source = str_view(&node->tree->text);
    return sv_make(source.ptr + node->start, node->end - node->start);
}

StrView kt_node_message(const KtNode *node) {
    if (!node->tree || node->message < 0 || (size_t)node->message >= node->tree->messages.len)
        return (StrView){0};
    return str_view(&node->tree->messages.items[node->message]);
}

KtNode *kt_node_child(const KtNode *node, KtTypeId type) {
    for (KtNode *child = node->first_child; child; child = child->next)
        if (child->type == type) return child;
    return NULL;
}

KtNode *kt_node_last_child(const KtNode *node, KtTypeId type) {
    for (KtNode *child = node->last_child; child; child = child->prev)
        if (child->type == type) return child;
    return NULL;
}

KtNodeList kt_node_children(const KtNode *node) {
    KtNodeList children = {0};
    for (KtNode *child = node->first_child; child; child = child->next)
        array_push(&children, child);
    return children;
}

KtNodeList kt_node_children_of_type(const KtNode *node, KtTypeId type) {
    KtNodeList children = {0};
    for (KtNode *child = node->first_child; child; child = child->next)
        if (child->type == type) array_push(&children, child);
    return children;
}

void kt_node_list_free(KtNodeList *nodes) {
    array_free(nodes);
}

KtNode *kt_node_next_non_trivia(const KtNode *node) {
    KtNode *next = node->next;
    while (next && kt_node_is_trivia(next)) next = next->next;
    return next;
}

KtNode *kt_node_prev_non_trivia(const KtNode *node) {
    KtNode *prev = node->prev;
    while (prev && kt_node_is_trivia(prev)) prev = prev->prev;
    return prev;
}

KtNode *kt_node_first_non_trivia_child(const KtNode *node) {
    KtNode *child = node->first_child;
    while (child && kt_node_is_trivia(child)) child = child->next;
    return child;
}

KtNode *kt_node_last_non_trivia_child(const KtNode *node) {
    KtNode *child = node->last_child;
    while (child && kt_node_is_trivia(child)) child = child->prev;
    return child;
}

KtNode *kt_node_ancestor(const KtNode *node, KtTypeId type) {
    for (KtNode *parent = node->parent; parent; parent = parent->parent)
        if (parent->type == type) return parent;
    return NULL;
}

const KtNode *kt_node_first_leaf(const KtNode *node) {
    if (kt_node_is_leaf(node)) return node;
    for (const KtNode *child = node->first_child; child; child = child->next) {
        const KtNode *leaf = kt_node_first_leaf(child);
        if (leaf) return leaf;
    }
    return NULL;
}

const KtNode *kt_node_last_leaf(const KtNode *node) {
    if (kt_node_is_leaf(node)) return node;
    for (const KtNode *child = node->last_child; child; child = child->prev) {
        const KtNode *leaf = kt_node_last_leaf(child);
        if (leaf) return leaf;
    }
    return NULL;
}

void kt_tree_init(KtTree *tree) {
    *tree = (KtTree){0};
}

void kt_tree_free(KtTree *tree) {
    str_free(&tree->text);
    array_free(&tree->nodes);
    for (size_t i = 0; i < tree->messages.len; i++) str_free(&tree->messages.items[i]);
    array_free(&tree->messages);
    for (size_t i = 0; i < tree->errors.len; i++) str_free(&tree->errors.items[i].message);
    array_free(&tree->errors);
    array_free(&tree->original_offsets);
    tree->depth_limited = false;
}

const KtNode *kt_tree_root(const KtTree *tree) {
    return tree->nodes.len ? tree->nodes.items : NULL;
}

typedef struct KtDumpEntry {
    const KtNode *node;
    size_t depth;
} KtDumpEntry;

Str kt_tree_dump(const KtTree *tree) {
    Str out = {0};
    const KtNode *root = kt_tree_root(tree);
    if (!root) return out;

    ARRAY(KtDumpEntry) stack = {0};
    array_push(&stack, ((KtDumpEntry){root, 0}));
    while (stack.len) {
        KtDumpEntry entry = array_pop(&stack);
        const KtNode *node = entry.node;
        for (size_t i = 0; i < entry.depth; i++) str_append_n(&out, "  ", 2);
        str_append_cstr(&out, kt_type_name(node->type));
        str_appendf(&out, " %" PRIu32 " %" PRIu32, node->start, node->end);
        if (kt_node_is_error(node)) {
            str_push(&out, ' ');
            str_append(&out, kt_node_message(node));
        }
        str_push(&out, '\n');
        for (const KtNode *child = node->last_child; child; child = child->prev)
            array_push(&stack, ((KtDumpEntry){child, entry.depth + 1}));
    }
    array_free(&stack);
    return out;
}

void kt_tree_line_col(const KtTree *tree, uint32_t offset, int *line, int *col) {
    int line_number = 1;
    int column = 1;
    size_t end = offset < tree->text.len ? offset : tree->text.len;
    for (size_t i = 0; i < end;) {
        unsigned char ch = (unsigned char)tree->text.ptr[i];
        if (ch == '\n') {
            line_number++;
            column = 1;
            i++;
            continue;
        }
        size_t len = ch < 0xC0 ? 1 : ch < 0xE0 ? 2 : ch < 0xF0 ? 3 : 4;
        column += len == 4 ? 2 : 1;
        i += len;
    }
    *line = line_number;
    *col = column;
}

uint32_t kt_tree_to_original(const KtTree *tree, uint32_t offset) {
    if (!tree->original_offsets.len) return offset;
    if (offset >= tree->original_offsets.len) return array_last(&tree->original_offsets);
    return tree->original_offsets.items[offset];
}

const KtNode *kt_tree_leaf_at(const KtTree *tree, uint32_t offset) {
    const KtNode *root = kt_tree_root(tree);
    const KtNode *node = root;
    while (node && !kt_node_is_leaf(node)) {
        const KtNode *pick = NULL;
        for (const KtNode *child = node->first_child; child; child = child->next) {
            if (child->start == child->end) continue;
            if (child->start <= offset && (offset < child->end || (child->end == offset && !child->next))) {
                pick = child;
                break;
            }
        }
        if (!pick) return node == root ? NULL : node;
        node = pick;
    }
    return node;
}

Str kt_normalize_line_ends(StrView in, KtOffsets *map) {
    Str out = {0};
    str_reserve(&out, in.len);
    if (map) {
        array_clear(map);
        array_reserve(map, in.len + 1);
    }
    for (size_t i = 0; i < in.len; i++) {
        char ch = in.ptr[i];
        if (map) array_push(map, (uint32_t)i);
        if (ch == '\r') {
            str_push(&out, '\n');
            if (i + 1 < in.len && in.ptr[i + 1] == '\n') i++;
        } else {
            str_push(&out, ch);
        }
    }
    if (map) array_push(map, (uint32_t)in.len);
    return out;
}
