// Go AST records and queries. Copyright 2009 The Go Authors. All rights reserved.
// BSD-style license; the full notice is in go_parse.c.

#include "go_ast_nodes.h"

#include <stdlib.h>
#include <string.h>

#include "base/mem.h"
#include "go_ast_bounds.h"
#include "go_comment_text.h"

#define GO_AST_NODE(name) _Static_assert(offsetof(GoAst##name, header) == 0, "AST header must come first");
#define GO_AST_ONE(field)
#define GO_AST_LIST(field)
#define GO_AST_END()
#include "go_ast_children.inc"
#undef GO_AST_NODE
#undef GO_AST_ONE
#undef GO_AST_LIST
#undef GO_AST_END

GoAstNodeKind go_ast_node_kind(const GoAstNode *node) {
    return node ? (GoAstNodeKind)((const GoAstHeader *)node)->kind : GO_AST_KIND_COUNT;
}

bool go_ast_is_type_element(const GoAstNode *expr) {
    switch (go_ast_node_kind(expr)) {
        case GO_AST_ArrayType:
        case GO_AST_StructType:
        case GO_AST_FuncType:
        case GO_AST_InterfaceType:
        case GO_AST_MapType:
        case GO_AST_ChanType:
            return true;
        case GO_AST_BinaryExpr: {
            const GoAstBinaryExpr *binary = expr;
            return go_ast_is_type_element(binary->X) || go_ast_is_type_element(binary->Y);
        }
        case GO_AST_UnaryExpr:
            return ((const GoAstUnaryExpr *)expr)->Op == GO_TOK_TILDE;
        case GO_AST_ParenExpr:
            return go_ast_is_type_element(((const GoAstParenExpr *)expr)->X);
        default:
            return false;
    }
}

static void destroy_node(void *node) {
    switch (go_ast_node_kind(node)) {
#define GO_AST_OWNED(name, fields) case GO_AST_##name: { GoAst##name *x = node; fields break; }
#define TEXT(field) str_free(&x->field.value_);
#define LIST(field) go_ast_list_free(&x->field.list_);
#include "go_ast_owned.inc"
#undef GO_AST_OWNED
#undef TEXT
#undef LIST
        default: break;
    }
}

GoAstNode *go_ast_new_node(GoAstStorage *storage, GoAstNodeKind kind) {
    static const size_t sizes[] = {
#define GO_AST_NODE(name) [GO_AST_##name] = sizeof(GoAst##name),
#define GO_AST_ONE(field)
#define GO_AST_LIST(field)
#define GO_AST_END()
#include "go_ast_children.inc"
#undef GO_AST_NODE
#undef GO_AST_ONE
#undef GO_AST_LIST
#undef GO_AST_END
    };
    if ((unsigned)kind >= GO_AST_KIND_COUNT) return NULL;
    GoAstNode *node = go_ast_storage_alloc(storage, sizes[kind]);
    memset(node, 0, sizes[kind]);
    ((GoAstHeader *)node)->kind = (uint8_t)kind;
    switch (kind) {
        case GO_AST_BasicLit: ((GoAstBasicLit *)node)->Kind = GO_TOK_INT; break;
        case GO_AST_ChanType: ((GoAstChanType *)node)->Dir = GO_AST_SEND | GO_AST_RECV; break;
        case GO_AST_IncDecStmt: ((GoAstIncDecStmt *)node)->Tok_ = GO_TOK_INC; break;
        case GO_AST_AssignStmt: ((GoAstAssignStmt *)node)->Tok_ = GO_TOK_ASSIGN; break;
        case GO_AST_BranchStmt: ((GoAstBranchStmt *)node)->Tok_ = GO_TOK_BREAK; break;
        case GO_AST_GenDecl: ((GoAstGenDecl *)node)->Tok_ = GO_TOK_IMPORT; break;
        default: break;
    }
    go_ast_storage_record(storage, node, destroy_node);
    return node;
}

// Use each list's element type to read its pointer objects.

#define GO_AST_TYPED_CHILDREN(Name, Type) \
    static void *Name##_at(const void *items, size_t index) { return ((Type *const *)items)[index]; } \
    static GoAstChildPart Name##_children(const Name *array) { \
        return (GoAstChildPart){.list = array->list_.items, .count = array->list_.len, .at = Name##_at}; \
    }

GO_AST_TYPED_CHILDREN(GoAstNodeArray, GoAstNode)
GO_AST_TYPED_CHILDREN(GoAstCommentArray, GoAstComment)
GO_AST_TYPED_CHILDREN(GoAstCommentGroupArray, GoAstCommentGroup)
GO_AST_TYPED_CHILDREN(GoAstFieldArray, GoAstField)
GO_AST_TYPED_CHILDREN(GoAstIdentArray, GoAstIdent)
GO_AST_TYPED_CHILDREN(GoAstImportSpecArray, GoAstImportSpec)
#undef GO_AST_TYPED_CHILDREN

#define CHILDREN(array) _Generic(&(array), \
    const GoAstNodeArray *: GoAstNodeArray_children, \
    const GoAstCommentArray *: GoAstCommentArray_children, \
    const GoAstCommentGroupArray *: GoAstCommentGroupArray_children, \
    const GoAstFieldArray *: GoAstFieldArray_children, \
    const GoAstIdentArray *: GoAstIdentArray_children, \
    const GoAstImportSpecArray *: GoAstImportSpecArray_children)(&(array))

GoAstChildPart go_ast_read_child_field(GoAstNode *node, GoAstChildField field) {
    switch (go_ast_node_kind(node)) {
#define GO_AST_NODE(name) case GO_AST_##name: { const GoAst##name *x = node; (void)x; switch (field) {
#define GO_AST_ONE(name) case GO_AST_CHILD_##name: return (GoAstChildPart){.node = x->name};
#define GO_AST_LIST(name) case GO_AST_CHILD_##name: return CHILDREN(x->name);
#define GO_AST_END() default: return (GoAstChildPart){0}; } }
#include "go_ast_children.inc"
#undef GO_AST_NODE
#undef GO_AST_ONE
#undef GO_AST_LIST
#undef GO_AST_END
        default: return (GoAstChildPart){0};
    }
}

static GoAstBoundChoice list_bound(GoAstChildPart list, bool last) {
    const GoAstNode *child = list.count ? list.at(list.list, last ? list.count - 1 : 0) : NULL;
    return (GoAstBoundChoice){.kind = GO_AST_BOUND_LIST, .child = child, .count = list.count};
}

static GoAstBoundChoices read_bound(const void *node, GoAstEndpoint endpoint) {
    switch (go_ast_node_kind(node)) {
#define GO_AST_BOUNDS(name, first, last) \
    case GO_AST_##name: { const GoAst##name *x = node; return endpoint == GO_AST_START ? first : last; }
#define CHOOSE(...) (GoAstBoundChoices){{__VA_ARGS__}}
#define POS(field) OFFSET(field, 0)
#define OFFSET(field, amount) (GoAstBoundChoice){.kind = GO_AST_BOUND_POSITION, .position = x->field, .delta = (int)(amount)}
#define VALID(field, amount) (GoAstBoundChoice){.kind = GO_AST_BOUND_VALID_POSITION, .position = x->field, .delta = (amount)}
#define CHILD(field) (GoAstBoundChoice){.kind = GO_AST_BOUND_CHILD, .child = x->field}
#define FIRST(field) list_bound(CHILDREN(x->field), false)
#define LAST(field) list_bound(CHILDREN(x->field), true)
#include "go_ast_bounds.inc"
#undef GO_AST_BOUNDS
#undef CHOOSE
#undef POS
#undef OFFSET
#undef VALID
#undef CHILD
#undef FIRST
#undef LAST
        default: return (GoAstBoundChoices){0};
    }
}
#undef CHILDREN

GoAstPos go_ast_node_start(const GoAstNode *node) { return go_ast_bound(node, GO_AST_START, read_bound); }
GoAstPos go_ast_node_end(const GoAstNode *node) { return go_ast_bound(node, GO_AST_END, read_bound); }

int go_ast_num_fields(const GoAstFieldList *fields) {
    if (!fields) return 0;
    int count = 0;
    GoAstField *const *items = fields->List.list_.items;
    for (size_t i = 0; i < fields->List.list_.len; ++i) {
        size_t names = items[i]->Names.list_.len;
        count += names ? (int)names : 1;
    }
    return count;
}

const GoAstNode *go_ast_unparen(const GoAstNode *node) {
    while (go_ast_node_kind(node) == GO_AST_ParenExpr) node = ((const GoAstParenExpr *)node)->X;
    return node;
}

Str go_ast_comment_group_text(const GoAstCommentGroup *group) {
    if (!group) return (Str){0};
    size_t count = group->List.list_.len;
    StrView *comments = xcalloc(count, sizeof(*comments));
    GoAstComment *const *items = group->List.list_.items;
    for (size_t i = 0; i < count; ++i) comments[i] = str_view(&items[i]->Text.value_);
    Str text = {0};
    go_comment_group_text(comments, count, &text);
    free(comments);
    return text;
}
