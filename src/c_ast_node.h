#ifndef MEP_C_AST_NODE_H
#define MEP_C_AST_NODE_H

#include "c_ast_fields.h"

typedef struct CNode CNode;
typedef struct CAstNodeList {
    CNode **items;
    size_t len, cap;
} CAstNodeList;

// Shallow declarator type used by navigation and diagnostics.
typedef struct CType {
    CAstTypeFields fields;
    Str spelling;  // Written type, normalized whitespace.
    Str base;      // Base type without pointer or array suffixes.
} CType;

struct CNode {
    CNodeKind kind;
    CPos start, end;
    CPos name_pos;  // Narrower identifier range used for hit testing.
    int name_end_col;
    unsigned flags;
    Str name;
    Str str_value;
    CType type;
    CAstNodeList kids;
    CAstNodeList body;
    CAstNodeList params;
    CAstNodeList orelse;
};


#ifdef __cplusplus
extern "C" {
#endif

// Nodes and their children use xmalloc/free-compatible storage.
void c_ast_node_list_free(CAstNodeList *list);
void c_ast_node_list_move(CAstNodeList *destination, CAstNodeList *source);
void c_ast_type_clear(CType *type);
void c_ast_node_clear(CNode *node);
void c_ast_node_free(CNode *node);

#ifdef __cplusplus
}
#endif
#endif
