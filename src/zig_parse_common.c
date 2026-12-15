// Zig parser recovery and shared grammar rules. See zig_ast_core.h for the upstream license.
#include "zig_parse_common.h"

static ZigTokenTag at(const ZigParseState *parser, ZigTokenIndex token) {
    return token < parser->token_count ? parser->tokens[token].tag : ZIG_TOKEN_eof;
}

static bool starts_declaration(ZigTokenTag token) {
    switch (token) {
        case ZIG_TOKEN_keyword_test:
        case ZIG_TOKEN_keyword_comptime:
        case ZIG_TOKEN_keyword_pub:
        case ZIG_TOKEN_keyword_export:
        case ZIG_TOKEN_keyword_extern:
        case ZIG_TOKEN_keyword_inline:
        case ZIG_TOKEN_keyword_noinline:
        case ZIG_TOKEN_keyword_threadlocal:
        case ZIG_TOKEN_keyword_const:
        case ZIG_TOKEN_keyword_var:
        case ZIG_TOKEN_keyword_fn: return true;
        default: return false;
    }
}

void zig_parse_recover(ZigParseState *parser, bool container) {
    uint32_t level = 0;
    while (parser->cursor < parser->token_count) {
        ZigTokenIndex token = parser->cursor;
        ZigTokenTag tag = at(parser, token);
        if (tag == ZIG_TOKEN_eof || (!level && tag == ZIG_TOKEN_r_brace)) return;
        if (container && !level &&
            (starts_declaration(tag) || (tag == ZIG_TOKEN_identifier && at(parser, token + 1) == ZIG_TOKEN_comma)))
            return;
        parser->cursor++;
        if (!level && (tag == ZIG_TOKEN_semicolon || (container && tag == ZIG_TOKEN_comma))) return;
        if (tag == ZIG_TOKEN_l_brace || (container && (tag == ZIG_TOKEN_l_paren || tag == ZIG_TOKEN_l_bracket))) {
            level++;
        } else if (level && (tag == ZIG_TOKEN_r_brace ||
                   (container && (tag == ZIG_TOKEN_r_paren || tag == ZIG_TOKEN_r_bracket)))) {
            level--;
        }
    }
}

bool zig_parse_expect_token(ZigParseState *parser, ZigTokenTag tag, ZigTokenIndex *token) {
    if (at(parser, parser->cursor) == tag && parser->cursor < parser->token_count) {
        *token = parser->cursor++;
        return true;
    }
    ZigAstError error = {.tag = ZIG_ERROR_expected_token, .token = parser->cursor, .expected_tag = tag};
    zig_parse_warn(parser, error);
    return false;
}

bool zig_parse_expect_semicolon(ZigParseState *parser, ZigErrorTag tag, bool recoverable) {
    if (at(parser, parser->cursor) == ZIG_TOKEN_semicolon) {
        parser->cursor++;
        return true;
    }
    ZigAstError error = {.tag = tag, .token = parser->cursor};
    zig_parse_warn(parser, error);
    return recoverable;
}

bool zig_parse_payload(ZigParseState *parser, ZigPayloadKind kind, ZigTokenIndex *payload) {
    *payload = ZIG_INDEX_NONE;
    if (at(parser, parser->cursor) != ZIG_TOKEN_pipe) return true;
    parser->cursor++;
    if (kind != ZIG_PAYLOAD_SIMPLE && at(parser, parser->cursor) == ZIG_TOKEN_asterisk) parser->cursor++;
    if (!zig_parse_expect_token(parser, ZIG_TOKEN_identifier, payload)) return false;
    ZigTokenIndex unused;
    if (kind == ZIG_PAYLOAD_POINTER_INDEX && at(parser, parser->cursor) == ZIG_TOKEN_comma) {
        parser->cursor++;
        if (!zig_parse_expect_token(parser, ZIG_TOKEN_identifier, &unused)) return false;
    }
    return zig_parse_expect_token(parser, ZIG_TOKEN_pipe, &unused);
}

ZigTokenIndex zig_parse_label(ZigParseState *parser, bool block) {
    const ZigTokenTag prefix[] = {block ? ZIG_TOKEN_identifier : ZIG_TOKEN_colon,
                                   block ? ZIG_TOKEN_colon : ZIG_TOKEN_identifier};
    ZigTokenIndex start = zig_parse_eat_tokens(zig_parse_ast_view(parser), &parser->cursor, prefix, 2);
    return start == ZIG_INDEX_NONE || block ? start : start + 1;
}

bool zig_parse_prefix_tag(ZigTokenTag token, ZigNodeTag *tag) {
    switch (token) {
        case ZIG_TOKEN_bang: *tag = ZIG_NODE_bool_not; return true;
        case ZIG_TOKEN_minus: *tag = ZIG_NODE_negation; return true;
        case ZIG_TOKEN_tilde: *tag = ZIG_NODE_bit_not; return true;
        case ZIG_TOKEN_minus_percent: *tag = ZIG_NODE_negation_wrap; return true;
        case ZIG_TOKEN_ampersand: *tag = ZIG_NODE_address_of; return true;
        case ZIG_TOKEN_keyword_try: *tag = ZIG_NODE_try_; return true;
        default: return false;
    }
}

ZigNodeIndex zig_parse_add_pointer(ZigParseState *parser, ZigTokenIndex token, ZigNodeIndex sentinel,
                                    ZigPtrModifiers m, ZigNodeIndex element, bool single) {
    if (single && m.bit_start != ZIG_INDEX_NONE) {
        const uint32_t extra[] = {ZIG_INDEX_NONE, m.align, m.addrspace, m.bit_start, m.bit_end};
        ZigSubRange range = zig_parse_append_extra(parser, extra, sizeof(extra) / sizeof(extra[0]));
        return zig_parse_add_node(parser, (ZigAstNode){ZIG_NODE_ptr_type_bit_range, token, {range.start, element}});
    }
    if (sentinel == ZIG_INDEX_NONE && m.addrspace == ZIG_INDEX_NONE)
        return zig_parse_add_node(parser, (ZigAstNode){ZIG_NODE_ptr_type_aligned, token, {m.align, element}});
    if (!single && m.align == ZIG_INDEX_NONE && m.addrspace == ZIG_INDEX_NONE)
        return zig_parse_add_node(parser, (ZigAstNode){ZIG_NODE_ptr_type_sentinel, token, {sentinel, element}});
    const uint32_t extra[] = {sentinel, m.align, m.addrspace};
    ZigSubRange range = zig_parse_append_extra(parser, extra, sizeof(extra) / sizeof(extra[0]));
    return zig_parse_add_node(parser, (ZigAstNode){ZIG_NODE_ptr_type, token, {range.start, element}});
}

static ZigNodeIndex leaf(ZigParseState *parser, ZigNodeTag tag) {
    ZigTokenIndex token = parser->cursor++;
    return zig_parse_add_node(parser, (ZigAstNode){tag, token, {0xAAAAAAAAu, 0xAAAAAAAAu}});
}

ZigNodeIndex zig_parse_primary_leaf(ZigParseState *parser) {
    ZigTokenIndex token = parser->cursor;
    switch (at(parser, token)) {
        case ZIG_TOKEN_char_literal: return leaf(parser, ZIG_NODE_char_literal);
        case ZIG_TOKEN_number_literal: return leaf(parser, ZIG_NODE_number_literal);
        case ZIG_TOKEN_keyword_unreachable: return leaf(parser, ZIG_NODE_unreachable_literal);
        case ZIG_TOKEN_keyword_anyframe: return leaf(parser, ZIG_NODE_anyframe_literal);
        case ZIG_TOKEN_string_literal: return leaf(parser, ZIG_NODE_string_literal);
        case ZIG_TOKEN_identifier:
            if (at(parser, token + 1) == ZIG_TOKEN_colon) {
                switch (at(parser, token + 2)) {
                    case ZIG_TOKEN_keyword_inline:
                    case ZIG_TOKEN_keyword_for:
                    case ZIG_TOKEN_keyword_while:
                    case ZIG_TOKEN_keyword_switch:
                    case ZIG_TOKEN_l_brace: return ZIG_INDEX_NONE;
                    default: break;
                }
            }
            return leaf(parser, ZIG_NODE_identifier);
        case ZIG_TOKEN_period:
            if (at(parser, token + 1) != ZIG_TOKEN_identifier) return ZIG_INDEX_NONE;
            parser->cursor++;
            return leaf(parser, ZIG_NODE_enum_literal);
        case ZIG_TOKEN_multiline_string_literal_line:
            do parser->cursor++; while (at(parser, parser->cursor) == ZIG_TOKEN_multiline_string_literal_line);
            return zig_parse_add_node(parser, (ZigAstNode){ZIG_NODE_multiline_string_literal, token,
                                                           {token, parser->cursor - 1}});
        default: return ZIG_INDEX_NONE;
    }
}

bool zig_parse_error_expression(ZigParseState *parser, ZigNodeIndex *out) {
    ZigTokenIndex start = parser->cursor++;
    if (at(parser, parser->cursor) != ZIG_TOKEN_l_brace) {
        ZigTokenIndex token;
        if (!zig_parse_expect_token(parser, ZIG_TOKEN_period, &token) ||
            !zig_parse_expect_token(parser, ZIG_TOKEN_identifier, &token)) return false;
        *out = zig_parse_add_node(parser, (ZigAstNode){ZIG_NODE_error_value, start, {0xAAAAAAAAu, 0xAAAAAAAAu}});
        return true;
    }
    parser->cursor++;
    while (at(parser, parser->cursor) != ZIG_TOKEN_r_brace) {
        ZigTokenIndex same_line, name;
        zig_parse_eat_doc_comments(parser->source, zig_parse_ast_view(parser), &parser->cursor, &same_line);
        if (same_line != ZIG_INDEX_NONE) {
            ZigAstError warning = {.tag = ZIG_ERROR_same_line_doc_comment, .token = same_line};
            zig_parse_warn(parser, warning);
        }
        if (!zig_parse_expect_token(parser, ZIG_TOKEN_identifier, &name)) return false;
        switch (at(parser, parser->cursor)) {
            case ZIG_TOKEN_comma: parser->cursor++; break;
            case ZIG_TOKEN_r_brace: break;
            case ZIG_TOKEN_colon:
            case ZIG_TOKEN_r_paren:
            case ZIG_TOKEN_r_bracket: {
                ZigTokenIndex unused;
                return zig_parse_expect_token(parser, ZIG_TOKEN_r_brace, &unused);
            }
            default: {
                ZigAstError warning = {.tag = ZIG_ERROR_expected_comma_after_field, .token = parser->cursor};
                zig_parse_warn(parser, warning);
                break;
            }
        }
    }
    ZigTokenIndex end = parser->cursor++;
    *out = zig_parse_add_node(parser, (ZigAstNode){ZIG_NODE_error_set_decl, start, {start + 1, end}});
    return true;
}

bool zig_parse_parameter_prefix(ZigParseState *parser) {
    switch (at(parser, parser->cursor)) {
        case ZIG_TOKEN_keyword_noalias:
        case ZIG_TOKEN_keyword_comptime: parser->cursor++; break;
        case ZIG_TOKEN_ellipsis3: parser->cursor++; return false;
        default: break;
    }
    const ZigTokenTag named[] = {ZIG_TOKEN_identifier, ZIG_TOKEN_colon};
    zig_parse_eat_tokens(zig_parse_ast_view(parser), &parser->cursor, named, 2);
    if (at(parser, parser->cursor) != ZIG_TOKEN_keyword_anytype) return true;
    parser->cursor++;
    return false;
}
