#ifndef MEP_R_FORMAT_AST_H
#define MEP_R_FORMAT_AST_H

#include "base/array.h"
#include "base/str.h"


typedef enum {
    RF_LEAF, RF_PAREN, RF_BLOCK, RF_UNARY, RF_BINARY, RF_CALL, RF_INDEX, RF_FUNC, RF_IF, RF_FOR, RF_WHILE, RF_REPEAT,
} RFNodeKind;

typedef struct RFNode RFNode;

typedef RFNode *RFChild;

typedef struct {
    Str text;
    int blanks;
} RFComment;

typedef ARRAY(RFComment) RFComments;

typedef struct {
    RFChild name, value;
    RFComments leading;
    Str trailing;
} RFArg;

typedef ARRAY(RFArg) RFArgs;
typedef ARRAY(RFChild) RFChildren;

struct RFNode {
    RFNodeKind kind;
    Str text, trailing, op_trailing;
    RFChildren kids;
    RFArgs args;
    RFComments leading, tail;
    int blanks, stmt_blanks;
    bool bracket2;
};

RFNode *r_format_node_new(RFNodeKind kind, StrView text);
void r_format_node_free(RFNode *node);
void r_format_node_add_child(RFNode *node, RFNode *child);
void r_format_node_add_arg(RFNode *node, RFNode *name, RFNode *value, StrView trailing);
void r_format_add_comment(RFComments *comments, StrView text, int blanks);
void r_format_normalize_assignment(RFNode *node);
void r_format_hoist_comments(RFNode *node);


#endif
