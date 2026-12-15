#include "tcl_format_internal.h"

void tcl_format_children_append(TclFormatChildren *children, TclFormatNode *const *nodes, size_t count) {
    if (!count) return;
    array_reserve(children, children->len + count);
    memcpy(children->items + children->len, nodes, count * sizeof(*nodes));
    children->len += count;
}

void tcl_format_children_set(TclFormatChildren *children, TclFormatNode *const *nodes, size_t count) {
    children->len = 0;
    tcl_format_children_append(children, nodes, count);
}

void tcl_format_arena_init(TclFormatArena *arena) {
    arena_init(&arena->storage);
    arena->nodes.len = arena->nodes.cap = 0;
    arena->nodes.items = NULL;
}

TclFormatNode *tcl_format_node_new(TclFormatArena *arena, TclFormatKind kind) {
    TclFormatNode *node = arena_alloc(&arena->storage, sizeof(*node));
    *node = (TclFormatNode){.kind = kind, .pos = {1, 1}, .end = {1, 1}};
    array_push(&arena->nodes, node);
    return node;
}

void tcl_format_arena_free(TclFormatArena *arena) {
    for (size_t i = 0; i < arena->nodes.len; ++i) {
        TclFormatNode *node = arena->nodes.items[i];
        array_free(&node->kids);
        str_free(&node->value);
        strlist_free(&node->block);
    }
    array_free(&arena->nodes);
    arena_free(&arena->storage);
}

const Str *tcl_format_node_contents(const TclFormatNode *node) {
    static const Str empty = STR_INIT;
    while (node) {
        switch (node->kind) {
        case TCL_FORMAT_BARE_WORD:
        case TCL_FORMAT_BRACED_WORD:
            return &node->value;
        case TCL_FORMAT_QUOTED_WORD:
            if (!node->kids.len) return &empty;
            if (node->kids.len != 1) return NULL;
            break;
        case TCL_FORMAT_ARG_EXPANSION:
            if (!node->kids.len) return NULL;
            break;
        default:
            return NULL;
        }
        node = node->kids.items[0];
    }
    return NULL;
}

bool tcl_format_same_tree(const TclFormatNode *left, const TclFormatNode *right) {
    if (left->kind != right->kind || left->braced != right->braced || left->paren != right->paren ||
        left->kids.len != right->kids.len || !sv_eq(str_view(&left->value), str_view(&right->value))) return false;
    for (size_t i = 0; i < left->kids.len; ++i) {
        if (!tcl_format_same_tree(left->kids.items[i], right->kids.items[i])) return false;
    }
    return true;
}

bool tcl_format_depth_enter(int *depth, int limit) {
    if (*depth >= limit) return false;
    ++*depth;
    return true;
}

void tcl_format_depth_leave(int *depth) {
    --*depth;
}
