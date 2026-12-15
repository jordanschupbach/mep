#ifndef MEP_GO_AST_WALK_H
#define MEP_GO_AST_WALK_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum GoAstNodeKind {
#define GO_AST_NODE(name) GO_AST_##name,
#define GO_AST_ONE(field)
#define GO_AST_LIST(field)
#define GO_AST_END()
#include "go_ast_children.inc"
#undef GO_AST_NODE
#undef GO_AST_ONE
#undef GO_AST_LIST
#undef GO_AST_END
    GO_AST_KIND_COUNT,
} GoAstNodeKind;

typedef enum GoAstChildField {
    GO_AST_CHILD_Elt,
    GO_AST_CHILD_Type,
    GO_AST_CHILD_Body,
    GO_AST_CHILD_Elts,
    GO_AST_CHILD_X,
    GO_AST_CHILD_Sel,
    GO_AST_CHILD_Index,
    GO_AST_CHILD_Indices,
    GO_AST_CHILD_Low,
    GO_AST_CHILD_High,
    GO_AST_CHILD_Max,
    GO_AST_CHILD_Fun,
    GO_AST_CHILD_Args,
    GO_AST_CHILD_Y,
    GO_AST_CHILD_Key,
    GO_AST_CHILD_Value,
    GO_AST_CHILD_Len,
    GO_AST_CHILD_Fields,
    GO_AST_CHILD_TypeParams,
    GO_AST_CHILD_Params,
    GO_AST_CHILD_Results,
    GO_AST_CHILD_Methods,
    GO_AST_CHILD_Decl,
    GO_AST_CHILD_Label,
    GO_AST_CHILD_Stmt,
    GO_AST_CHILD_Chan,
    GO_AST_CHILD_Lhs,
    GO_AST_CHILD_Rhs,
    GO_AST_CHILD_Call,
    GO_AST_CHILD_List,
    GO_AST_CHILD_Init,
    GO_AST_CHILD_Cond,
    GO_AST_CHILD_Else,
    GO_AST_CHILD_Tag,
    GO_AST_CHILD_Assign,
    GO_AST_CHILD_Comm,
    GO_AST_CHILD_Post,
    GO_AST_CHILD_Doc,
    GO_AST_CHILD_Name,
    GO_AST_CHILD_Path,
    GO_AST_CHILD_Comment,
    GO_AST_CHILD_Names,
    GO_AST_CHILD_Values,
    GO_AST_CHILD_Specs,
    GO_AST_CHILD_Recv,
    GO_AST_CHILD_Decls,
    GO_AST_CHILD_END,
} GoAstChildField;

typedef void *(*GoAstChildAt)(const void *list, size_t index);

typedef struct GoAstChildPart {
    void *node;
    const void *list;
    size_t count;
    GoAstChildAt at;
} GoAstChildPart;

typedef GoAstChildPart (*GoAstReadChildField)(void *node, GoAstChildField field);

typedef struct GoAstChildCursor {
    void *node;
    GoAstReadChildField read;
    GoAstNodeKind kind;
    size_t field, index;
    GoAstChildPart part;
} GoAstChildCursor;

/** @brief Cursor over a node's non-null children in Go AST walk order. */
GoAstChildCursor go_ast_child_cursor(void *node, GoAstNodeKind kind, GoAstReadChildField read);
/** @brief Returns the next borrowed child, or NULL once all fields are visited. */
void *go_ast_child_next(GoAstChildCursor *cursor);

#ifdef __cplusplus
}
#endif
#endif
