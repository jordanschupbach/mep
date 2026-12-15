#ifndef MEP_GO_AST_BOUNDS_H
#define MEP_GO_AST_BOUNDS_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum GoAstEndpoint {
    GO_AST_START,
    GO_AST_END,
} GoAstEndpoint;

typedef enum GoAstBoundKind {
    GO_AST_BOUND_NONE,
    GO_AST_BOUND_POSITION,
    GO_AST_BOUND_VALID_POSITION,
    GO_AST_BOUND_CHILD,
    GO_AST_BOUND_LIST,
} GoAstBoundKind;

typedef struct GoAstBoundChoice {
    GoAstBoundKind kind;
    int position, delta;
    const void *child;
    size_t count;
} GoAstBoundChoice;

typedef struct GoAstBoundChoices {
    GoAstBoundChoice items[3];
} GoAstBoundChoices;

typedef GoAstBoundChoices (*GoAstReadBound)(const void *node, GoAstEndpoint endpoint);

/** @brief Resolves an AST bound in Go's byte-offset-plus-one position convention. */
int go_ast_bound(const void *node, GoAstEndpoint endpoint, GoAstReadBound read);

#ifdef __cplusplus
}
#endif
#endif
