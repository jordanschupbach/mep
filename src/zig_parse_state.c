// Zig parser storage, ported from Zig under the license in zig_ast_core.h.
#include "zig_parse_state.h"

#include <stdlib.h>
#include <string.h>

ZigParseState zig_parse_state(StrView source, const ZigAstTokenEntry *tokens, size_t count) {
    ZigParseState out = {0};
    out.source = source;
    out.tokens = tokens;
    out.token_count = count;
    // Most syntax trees have about one node per two tokens.
    array_reserve(&out.nodes, (count + 2) / 2);
    return out;
}

void zig_parse_state_free(ZigParseState *parser) {
    array_free(&parser->nodes);
    array_free(&parser->extra);
    array_free(&parser->scratch);
    array_free(&parser->errors);
}

ZigAstView zig_parse_ast_view(const ZigParseState *parser) {
    return (ZigAstView){parser->nodes.items, parser->tokens, parser->extra.items, parser->token_count};
}

bool zig_parse_enter(ZigParseState *parser) {
    if (parser->depth == ZIG_MAX_NESTING) return false;
    parser->depth++;
    return true;
}

ZigNodeIndex zig_parse_add_node(ZigParseState *parser, ZigAstNode node) {
    ZigNodeIndex index = (ZigNodeIndex)parser->nodes.len;
    array_push(&parser->nodes, node);
    return index;
}

void zig_parse_unreserve_node(ZigParseState *parser, size_t index) {
    // Preserve the reserved slot so references and node indices remain stable.
    parser->nodes.items[index].tag = ZIG_NODE_unreachable_literal;
    parser->nodes.items[index].main_token = parser->cursor;
}

ZigSubRange zig_parse_append_extra(ZigParseState *parser, const uint32_t *items, size_t count) {
    size_t start = parser->extra.len;
    if (count) {
        // Callers pass scratch storage or a local record, separate from extra.
        array_reserve(&parser->extra, start + count);
        memcpy(parser->extra.items + start, items, count * sizeof(*items));
        parser->extra.len += count;
    }
    return (ZigSubRange){(ZigExtraIndex)start, (ZigExtraIndex)parser->extra.len};
}

void zig_parse_scratch_push(ZigParseState *parser, ZigNodeIndex node) {
    array_push(&parser->scratch, node);
}

void zig_parse_warn(ZigParseState *parser, ZigAstError error) {
    zig_parse_normalize_error(parser->source, zig_parse_ast_view(parser), &error);
    array_push(&parser->errors, error);
}

void zig_parse_nesting_error(ZigParseState *parser, bool zon) {
    ZigTokenIndex token = parser->cursor < parser->token_count
        ? parser->cursor : (ZigTokenIndex)(parser->token_count - 1);
    ZigAstError error = {.tag = ZIG_ERROR_nesting_too_deep, .token = token};
    array_insert(&parser->errors, 0, error);
    parser->nodes.len = 1;
    parser->extra.len = 0;
    parser->nodes.items[0].data = zon ? (ZigAstData){0xAAAAAAAAu, 0xAAAAAAAAu} : (ZigAstData){0, 0};
}
