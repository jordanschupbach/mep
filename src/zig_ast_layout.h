#ifndef MEP_ZIG_AST_LAYOUT_H
#define MEP_ZIG_AST_LAYOUT_H

#include "zig_ast_core.h"

typedef ZigNodeTag ZigAstNodeTag;
typedef ZigTokenTag ZigAstTokenTag;

/// Node.Data: an untagged pair of u32s; the node's tag says which view
/// applies. Each accessor mirrors one of Zig's union fields.
typedef struct ZigAstData {
    uint32_t lhs, rhs;
} ZigAstData;

typedef struct ZigAstNode {
    ZigAstNodeTag tag;
    ZigTokenIndex main_token;
    ZigAstData data;
} ZigAstNode;

typedef struct ZigAstTokenEntry {
    ZigAstTokenTag tag;
    ZigByteOffset start;
} ZigAstTokenEntry;

typedef struct ZigAstError {
    ZigErrorTag tag;
    bool is_note, token_is_prev;
    ZigTokenIndex token;
    ZigTokenTag expected_tag;
    size_t offset;
} ZigAstError;


typedef struct ZigAstView {
    const ZigAstNode *nodes;
    const ZigAstTokenEntry *tokens;
    const uint32_t *extra;
    size_t token_count;
} ZigAstView;

ZigTokenIndex zig_ast_first_token(ZigAstView ast, ZigNodeIndex node);
ZigTokenIndex zig_ast_last_token(ZigAstView ast, ZigNodeIndex node);

#endif
