// Go AST child order. Copyright 2009 The Go Authors. All rights reserved.
// BSD-style license; the full notice is in go_parse.c.

#include "go_ast_walk.h"

#include <stdbool.h>

typedef struct ChildFields {
    GoAstChildField items[6];
} ChildFields;

// A sentinel terminates the fields for each node kind, including leaves.
#define GO_AST_NODE(name) [GO_AST_##name] = {.items = {
#define GO_AST_ONE(field) GO_AST_CHILD_##field,
#define GO_AST_LIST(field) GO_AST_CHILD_##field,
#define GO_AST_END() GO_AST_CHILD_END}},
static const ChildFields fields[] = {
#include "go_ast_children.inc"
};
#undef GO_AST_NODE
#undef GO_AST_ONE
#undef GO_AST_LIST
#undef GO_AST_END

GoAstChildCursor go_ast_child_cursor(void *node, GoAstNodeKind kind, GoAstReadChildField read) {
    return (GoAstChildCursor){.node = node, .kind = kind, .read = read};
}

void *go_ast_child_next(GoAstChildCursor *cursor) {
    if (!cursor->node || (unsigned)cursor->kind >= GO_AST_KIND_COUNT) return NULL;
    while (true) {
        while (cursor->index < cursor->part.count) {
            void *child = cursor->part.at(cursor->part.list, cursor->index++);
            if (child) return child;
        }
        GoAstChildField field = fields[cursor->kind].items[cursor->field];
        if (field == GO_AST_CHILD_END) return NULL;
        ++cursor->field;
        cursor->part = cursor->read(cursor->node, field);
        cursor->index = 0;
        if (cursor->part.node) return cursor->part.node;
    }
}
