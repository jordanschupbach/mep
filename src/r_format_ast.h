#ifndef MEP_R_FORMAT_AST_H
#define MEP_R_FORMAT_AST_H

#include "base/array.h"
#include "base/str.h"

#ifdef __cplusplus
#include "base/cxx_fields.h"
#define RF_AST_FIELD(cxx, c) cxx
enum class RFNodeKind : int { Leaf, Paren, Block, Unary, Binary, Call, Index, Func, If, For, While, Repeat };
extern "C" {
#else
#define RF_AST_FIELD(cxx, c) c
typedef enum {
    RF_LEAF, RF_PAREN, RF_BLOCK, RF_UNARY, RF_BINARY, RF_CALL, RF_INDEX, RF_FUNC, RF_IF, RF_FOR, RF_WHILE, RF_REPEAT,
} RFNodeKind;
#endif

typedef struct RFNode RFNode;

#ifdef __cplusplus
struct RFChild {
    RFNode *value;
    RFNode *get() const { return value; }
    RFNode *operator->() const { return value; }
    explicit operator bool() const { return value != nullptr; }
};
#else
typedef RFNode *RFChild;
#endif

typedef struct {
    RF_AST_FIELD(mep_cxx::StrField, Str) text;
    int blanks;
} RFComment;

typedef RF_AST_FIELD(mep_cxx::ListField<RFComment>, ARRAY(RFComment)) RFComments;

typedef struct {
    RFChild name, value;
    RFComments leading;
    RF_AST_FIELD(mep_cxx::StrField, Str) trailing;
} RFArg;

typedef RF_AST_FIELD(mep_cxx::ListField<RFArg>, ARRAY(RFArg)) RFArgs;
typedef RF_AST_FIELD(mep_cxx::ListField<RFChild>, ARRAY(RFChild)) RFChildren;

struct RFNode {
    RFNodeKind kind;
    RF_AST_FIELD(mep_cxx::StrField, Str) text, trailing, op_trailing;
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

#undef RF_AST_FIELD

#ifdef __cplusplus
}
#endif
#endif
