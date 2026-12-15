#ifndef MEP_ZIG_PARSE_STATE_H
#define MEP_ZIG_PARSE_STATE_H

#include "zig_parse_token.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct ZigParseState {
    StrView source;
    const ZigAstTokenEntry *tokens;
    size_t token_count;
    ZigTokenIndex cursor;
    uint32_t depth;
    ARRAY(ZigAstNode) nodes;
    ARRAY(uint32_t) extra;
    ARRAY(ZigNodeIndex) scratch;
    ARRAY(ZigAstError) errors;
} ZigParseState;

ZigParseState zig_parse_state(StrView source, const ZigAstTokenEntry *tokens, size_t count);
void zig_parse_state_free(ZigParseState *parser);
ZigAstView zig_parse_ast_view(const ZigParseState *parser);
bool zig_parse_enter(ZigParseState *parser);
ZigNodeIndex zig_parse_add_node(ZigParseState *parser, ZigAstNode node);
void zig_parse_unreserve_node(ZigParseState *parser, size_t index);
ZigSubRange zig_parse_append_extra(ZigParseState *parser, const uint32_t *items, size_t count);
void zig_parse_scratch_push(ZigParseState *parser, ZigNodeIndex node);
void zig_parse_warn(ZigParseState *parser, ZigAstError error);
void zig_parse_nesting_error(ZigParseState *parser, bool zon);

#ifdef __cplusplus
}
#endif
#endif
