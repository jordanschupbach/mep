// Go AST position rules. Copyright 2009 The Go Authors. All rights reserved.
// BSD-style license; the full notice is in go_parse.c.

#include "go_ast_bounds.h"

int go_ast_bound(const void *node, GoAstEndpoint endpoint, GoAstReadBound read) {
    while (node) {
        GoAstBoundChoices choices = read(node, endpoint);
        node = NULL;
        for (size_t i = 0; i < sizeof(choices.items) / sizeof(choices.items[0]); ++i) {
            const GoAstBoundChoice *choice = &choices.items[i];
            switch (choice->kind) {
                case GO_AST_BOUND_NONE:
                    return 0;
                case GO_AST_BOUND_POSITION:
                    return choice->position + choice->delta;
                case GO_AST_BOUND_VALID_POSITION:
                    if (choice->position) return choice->position + choice->delta;
                    continue;
                case GO_AST_BOUND_CHILD:
                    if (!choice->child) continue;
                    node = choice->child;
                    break;
                case GO_AST_BOUND_LIST:
                    if (!choice->count) continue;
                    node = choice->child;
                    break;
            }
            // Once a child or list endpoint wins, its position is definitive.
            break;
        }
    }
    return 0;
}
