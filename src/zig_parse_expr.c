// Zig prefix, binary, and assignment expression rules. See zig_ast_core.h for the upstream license.
#include "zig_parse_expr.h"
static ZigParseStatus container_decl(const ZigExprRules *rules, ZigNodeIndex *out);
static ZigParseStatus primary_type(const ZigExprRules *rules, ZigNodeIndex *out);

#include <assert.h>

#include "zig_tokenizer.h"

static ZigTokenTag current(const ZigParseState *parser) {
    return parser->cursor < parser->token_count ? parser->tokens[parser->cursor].tag : ZIG_TOKEN_eof;
}

static void warn(ZigParseState *parser, ZigErrorTag tag, ZigTokenIndex token) {
    ZigAstError error = {.tag = tag, .token = token};
    zig_parse_warn(parser, error);
}

static ZigParseStatus expected(ZigParseState *parser, ZigErrorTag tag) {
    warn(parser, tag, parser->cursor);
    return ZIG_PARSE_INVALID;
}

static ZigParseStatus assembly(const ZigExprRules *rules, ZigNodeIndex *out);
static ZigParseStatus primary(const ZigExprRules *rules, ZigNodeIndex *out);

static ZigParseStatus prefix(const ZigExprRules *rules, ZigNodeIndex *out) {
    ZigParseState *parser = rules->parser;
    if (!zig_parse_enter(parser)) return ZIG_PARSE_TOO_DEEP;
    ZigNodeTag tag;
    ZigParseStatus status;
    if (zig_parse_prefix_tag(current(parser), &tag)) {
        ZigTokenIndex token = parser->cursor++;
        ZigNodeIndex child;
        status = prefix(rules, &child);
        if (status == ZIG_PARSE_OK) {
            if (child == ZIG_INDEX_NONE) status = expected(parser, ZIG_ERROR_expected_prefix_expr);
            else *out = zig_parse_add_node(parser, (ZigAstNode){tag, token, {child, 0xAAAAAAAAu}});
        }
    } else {
        status = primary(rules, out);
    }
    parser->depth--;
    return status;
}

ZigParseStatus zig_parse_block(const ZigExprRules *rules, ZigNodeIndex *out) {
    ZigParseState *parser = rules->parser;
    *out = ZIG_INDEX_NONE;
    if (current(parser) != ZIG_TOKEN_l_brace) return ZIG_PARSE_OK;
    ZigTokenIndex brace = parser->cursor++;
    if (!zig_parse_enter(parser)) return ZIG_PARSE_TOO_DEEP;

    size_t top = parser->scratch.len;
    ZigParseStatus status = ZIG_PARSE_OK;
    while (current(parser) != ZIG_TOKEN_r_brace) {
        ZigNodeIndex statement;
        status = zig_parse_statement(rules, true, &statement);
        if (status == ZIG_PARSE_INVALID) {
            zig_parse_recover(parser, false);
            if (current(parser) == ZIG_TOKEN_eof) goto done;
            status = ZIG_PARSE_OK;
            continue;
        }
        if (status != ZIG_PARSE_OK) goto done;
        if (statement == ZIG_INDEX_NONE) break;
        zig_parse_scratch_push(parser, statement);
    }

    ZigTokenIndex close;
    if (!zig_parse_expect_token(parser, ZIG_TOKEN_r_brace, &close)) {
        status = ZIG_PARSE_INVALID;
        goto done;
    }

    size_t count = parser->scratch.len - top;
    bool semicolon = count && parser->tokens[close - 1].tag == ZIG_TOKEN_semicolon;
    if (count <= 2) {
        *out = zig_parse_add_node(parser, (ZigAstNode){
            semicolon ? ZIG_NODE_block_two_semicolon : ZIG_NODE_block_two, brace,
            {count ? parser->scratch.items[top] : ZIG_INDEX_NONE,
             count == 2 ? parser->scratch.items[top + 1] : ZIG_INDEX_NONE}});
    } else {
        ZigSubRange span = zig_parse_append_extra(parser, parser->scratch.items + top, count);
        *out = zig_parse_add_node(parser, (ZigAstNode){
            semicolon ? ZIG_NODE_block_semicolon : ZIG_NODE_block, brace, {span.start, span.end}});
    }

done:
    parser->scratch.len = top;
    parser->depth--;
    return status;
}

static void check_spacing(ZigParseState *parser, ZigTokenTag tag, ZigTokenIndex token) {
    size_t start = parser->tokens[token].start;
    size_t end = start + zig_token_lexeme(tag).len;
    char before = start ? parser->source.ptr[start - 1] : '\0';
    char after = end < parser->source.len ? parser->source.ptr[end] : '\0';
    if (tag == ZIG_TOKEN_ampersand && after == '&')
        warn(parser, ZIG_ERROR_invalid_ampersand_ampersand, token);
    else if (zig_parse_whitespace(before) != zig_parse_whitespace(after))
        warn(parser, ZIG_ERROR_mismatched_binary_op_whitespace, token);
}

static ZigParseStatus expression(const ZigExprRules *rules, int min_prec, ZigNodeIndex *out) {
    ZigParseState *parser = rules->parser;
    ZigParseStatus status = prefix(rules, out);
    if (status != ZIG_PARSE_OK || *out == ZIG_INDEX_NONE) return status;

    int banned_prec = -1;
    for (;;) {
        ZigTokenTag tag = current(parser);
        ZigOperator op = zig_parse_binary_operator(tag);
        if (op.precedence < min_prec) return ZIG_PARSE_OK;
        if (op.precedence == banned_prec) return expected(parser, ZIG_ERROR_chained_comparison_operators);

        ZigTokenIndex token = parser->cursor++, payload;
        if (tag == ZIG_TOKEN_keyword_catch && !zig_parse_payload(parser, ZIG_PAYLOAD_SIMPLE, &payload))
            return ZIG_PARSE_INVALID;
        ZigNodeIndex rhs;
        status = expression(rules, op.precedence + 1, &rhs);
        if (status != ZIG_PARSE_OK) return status;
        if (rhs == ZIG_INDEX_NONE) {
            warn(parser, ZIG_ERROR_expected_expr, parser->cursor);
            return ZIG_PARSE_OK;
        }
        check_spacing(parser, tag, token);
        *out = zig_parse_add_node(parser, (ZigAstNode){op.node_tag, token, {*out, rhs}});
        if (op.non_associative) banned_prec = op.precedence;
    }
}

ZigParseStatus zig_parse_expression(const ZigExprRules *rules, ZigNodeIndex *out) {
    return expression(rules, 0, out);
}

static ZigParseStatus required_expr(const ZigExprRules *rules, ZigNodeIndex *out) {
    ZigParseStatus status = zig_parse_expression(rules, out);
    return status == ZIG_PARSE_OK && *out == ZIG_INDEX_NONE ? expected(rules->parser, ZIG_ERROR_expected_expr) : status;
}

static ZigParseStatus destructuring_assignment(const ZigExprRules *rules, ZigNodeIndex lhs, ZigNodeIndex *out) {
    ZigParseState *parser = rules->parser;
    size_t top = parser->scratch.len;
    zig_parse_scratch_push(parser, lhs);

    ZigParseStatus status = ZIG_PARSE_OK;
    while (current(parser) == ZIG_TOKEN_comma) {
        parser->cursor++;
        ZigNodeIndex item;
        status = required_expr(rules, &item);
        if (status != ZIG_PARSE_OK) goto done;
        zig_parse_scratch_push(parser, item);
    }
    ZigTokenIndex equal;
    if (!zig_parse_expect_token(parser, ZIG_TOKEN_equal, &equal)) {
        status = ZIG_PARSE_INVALID;
        goto done;
    }
    ZigNodeIndex rhs;
    status = required_expr(rules, &rhs);
    if (status == ZIG_PARSE_OK) {
        uint32_t count = (uint32_t)(parser->scratch.len - top);
        assert(count > 1);
        ZigSubRange info = zig_parse_append_extra(parser, &count, 1);
        zig_parse_append_extra(parser, parser->scratch.items + top, count);
        *out = zig_parse_add_node(parser, (ZigAstNode){ZIG_NODE_assign_destructure, equal, {info.start, rhs}});
    }
done:
    parser->scratch.len = top;
    return status;
}

ZigParseStatus zig_parse_finish_assignment(const ZigExprRules *rules, ZigNodeIndex lhs, bool destructure,
                                           ZigNodeIndex *out) {
    ZigParseState *parser = rules->parser;
    ZigTokenTag tag = current(parser);
    if (destructure && tag == ZIG_TOKEN_comma) return destructuring_assignment(rules, lhs, out);

    ZigNodeTag op;
    if (!zig_parse_assignment_tag(tag, &op)) {
        *out = lhs;
        return ZIG_PARSE_OK;
    }
    ZigTokenIndex token = parser->cursor++;
    ZigNodeIndex rhs;
    ZigParseStatus status = required_expr(rules, &rhs);
    if (status == ZIG_PARSE_OK) *out = zig_parse_add_node(parser, (ZigAstNode){op, token, {lhs, rhs}});
    return status;
}

ZigParseStatus zig_parse_assignment(const ZigExprRules *rules, bool destructure, ZigNodeIndex *out) {
    ZigParseStatus status = zig_parse_expression(rules, out);
    if (status != ZIG_PARSE_OK || *out == ZIG_INDEX_NONE) return status;
    return zig_parse_finish_assignment(rules, *out, destructure, out);
}

static ZigTokenTag token_tag(const ZigParseState *parser, ZigTokenIndex token) {
    return token < parser->token_count ? parser->tokens[token].tag : ZIG_TOKEN_eof;
}

static ZigParseStatus arguments(const ZigExprRules *rules, bool builtin, ZigTokenIndex token,
                                 ZigNodeIndex callee, ZigNodeIndex *out) {
    ZigParseState *parser = rules->parser;
    size_t top = parser->scratch.len;
    ZigParseStatus status = ZIG_PARSE_OK;
    while (current(parser) != ZIG_TOKEN_r_paren) {
        ZigNodeIndex param;
        status = required_expr(rules, &param);
        if (status != ZIG_PARSE_OK) goto done;
        zig_parse_scratch_push(parser, param);
        ZigTokenTag next = current(parser);
        if (next == ZIG_TOKEN_comma) {
            parser->cursor++;
        } else if (next != ZIG_TOKEN_r_paren) {
            if (!builtin && (next == ZIG_TOKEN_colon || next == ZIG_TOKEN_r_brace || next == ZIG_TOKEN_r_bracket)) {
                ZigTokenIndex unused;
                zig_parse_expect_token(parser, ZIG_TOKEN_r_paren, &unused);
                status = ZIG_PARSE_INVALID;
                goto done;
            }
            warn(parser, ZIG_ERROR_expected_comma_after_arg, parser->cursor);
        }
    }
    parser->cursor++;
    bool comma = token_tag(parser, parser->cursor - 2) == ZIG_TOKEN_comma;
    size_t count = parser->scratch.len - top;
    const ZigNodeIndex *items = count ? parser->scratch.items + top : NULL;
    if (builtin && count <= 2) {
        ZigNodeTag tag = comma ? ZIG_NODE_builtin_call_two_comma : ZIG_NODE_builtin_call_two;
        *out = zig_parse_add_node(parser, (ZigAstNode){tag, token,
            {count ? items[0] : ZIG_INDEX_NONE, count == 2 ? items[1] : ZIG_INDEX_NONE}});
    } else if (!builtin && count <= 1) {
        ZigNodeTag tag = comma ? ZIG_NODE_call_one_comma : ZIG_NODE_call_one;
        *out = zig_parse_add_node(parser, (ZigAstNode){tag, token, {callee, count ? items[0] : ZIG_INDEX_NONE}});
    } else {
        ZigSubRange span = zig_parse_append_extra(parser, items, count);
        if (builtin) {
            ZigNodeTag tag = comma ? ZIG_NODE_builtin_call_comma : ZIG_NODE_builtin_call;
            *out = zig_parse_add_node(parser, (ZigAstNode){tag, token, {span.start, span.end}});
        } else {
            uint32_t range[] = {span.start, span.end};
            ZigExtraIndex extra = zig_parse_append_extra(parser, range, 2).start;
            ZigNodeTag tag = comma ? ZIG_NODE_call_comma : ZIG_NODE_call;
            *out = zig_parse_add_node(parser, (ZigAstNode){tag, token, {callee, extra}});
        }
    }
done:
    parser->scratch.len = top;
    return status;
}

ZigParseStatus zig_parse_builtin_call(const ZigExprRules *rules, ZigNodeIndex *out) {
    ZigParseState *parser = rules->parser;
    assert(current(parser) == ZIG_TOKEN_builtin);
    ZigTokenIndex token = parser->cursor++;
    if (current(parser) != ZIG_TOKEN_l_paren) {
        warn(parser, ZIG_ERROR_expected_param_list, parser->cursor);
        *out = zig_parse_add_node(parser, (ZigAstNode){ZIG_NODE_identifier, token, {0xAAAAAAAAu, 0xAAAAAAAAu}});
        return ZIG_PARSE_OK;
    }
    parser->cursor++;
    return arguments(rules, true, token, ZIG_INDEX_NONE, out);
}

static ZigParseStatus index_suffix(const ZigExprRules *rules, ZigNodeIndex lhs, ZigNodeIndex *out) {
    ZigParseState *parser = rules->parser;
    ZigTokenIndex bracket = parser->cursor++;
    ZigNodeIndex index;
    ZigParseStatus status = required_expr(rules, &index);
    if (status != ZIG_PARSE_OK) return status;
    ZigNodeTag tag = ZIG_NODE_array_access;
    ZigNodeIndex rhs = index;
    uint32_t range[] = {index, ZIG_INDEX_NONE, ZIG_INDEX_NONE};
    size_t count = 0;
    if (current(parser) == ZIG_TOKEN_ellipsis2) {
        parser->cursor++;
        status = zig_parse_expression(rules, &range[1]);
        if (status != ZIG_PARSE_OK) return status;
        if (current(parser) == ZIG_TOKEN_colon) {
            parser->cursor++;
            status = required_expr(rules, &range[2]);
            if (status != ZIG_PARSE_OK) return status;
            tag = ZIG_NODE_slice_sentinel;
            count = 3;
        } else if (range[1] != ZIG_INDEX_NONE) {
            tag = ZIG_NODE_slice;
            count = 2;
        } else {
            tag = ZIG_NODE_slice_open;
        }
    }
    ZigTokenIndex close;
    if (!zig_parse_expect_token(parser, ZIG_TOKEN_r_bracket, &close)) return ZIG_PARSE_INVALID;
    if (count) rhs = zig_parse_append_extra(parser, range, count).start;
    *out = zig_parse_add_node(parser, (ZigAstNode){tag, bracket, {lhs, rhs}});
    return ZIG_PARSE_OK;
}

static ZigParseStatus suffix_op(const ZigExprRules *rules, ZigNodeIndex lhs, ZigNodeIndex *out) {
    ZigParseState *parser = rules->parser;
    ZigTokenIndex token = parser->cursor;
    ZigTokenTag tag = current(parser);
    *out = ZIG_INDEX_NONE;
    switch (tag) {
        case ZIG_TOKEN_l_bracket: return index_suffix(rules, lhs, out);
        case ZIG_TOKEN_invalid_periodasterisks:
        case ZIG_TOKEN_period_asterisk:
            if (tag == ZIG_TOKEN_invalid_periodasterisks) warn(parser, ZIG_ERROR_asterisk_after_ptr_deref, token);
            parser->cursor++;
            *out = zig_parse_add_node(parser, (ZigAstNode){ZIG_NODE_deref, token, {lhs, 0xAAAAAAAAu}});
            break;
        case ZIG_TOKEN_period: {
            ZigTokenTag next = token_tag(parser, token + 1);
            if (next == ZIG_TOKEN_identifier || next == ZIG_TOKEN_question_mark) {
                parser->cursor += 2;
                ZigNodeTag kind = next == ZIG_TOKEN_identifier ? ZIG_NODE_field_access : ZIG_NODE_unwrap_optional;
                *out = zig_parse_add_node(parser, (ZigAstNode){kind, token, {lhs, token + 1}});
            } else if (next != ZIG_TOKEN_l_brace) {
                parser->cursor++;
                warn(parser, ZIG_ERROR_expected_suffix_op, parser->cursor);
            }
            break;
        }
        default: break;
    }
    return ZIG_PARSE_OK;
}

static ZigParseStatus required_type(const ZigExprRules *rules, ZigNodeIndex *out) {
    ZigParseStatus status = zig_parse_type_expression(rules, out);
    return status == ZIG_PARSE_OK && *out == ZIG_INDEX_NONE
        ? expected(rules->parser, ZIG_ERROR_expected_type_expr) : status;
}

ZigParseStatus zig_parse_error_union(const ZigExprRules *rules, ZigNodeIndex *out) {
    ZigParseState *parser = rules->parser;
    ZigParseStatus status = primary_type(rules, out);
    if (status != ZIG_PARSE_OK || *out == ZIG_INDEX_NONE) return status;

    for (;;) {
        ZigNodeIndex suffix;
        status = suffix_op(rules, *out, &suffix);
        if (status != ZIG_PARSE_OK) return status;
        if (suffix != ZIG_INDEX_NONE) {
            *out = suffix;
        } else if (current(parser) == ZIG_TOKEN_l_paren) {
            ZigTokenIndex token = parser->cursor++;
            status = arguments(rules, false, token, *out, out);
            if (status != ZIG_PARSE_OK) return status;
        } else {
            break;
        }
    }
    if (current(parser) == ZIG_TOKEN_bang) {
        ZigTokenIndex bang = parser->cursor++;
        ZigNodeIndex rhs;
        status = required_type(rules, &rhs);
        if (status == ZIG_PARSE_OK) *out = zig_parse_add_node(parser, (ZigAstNode){ZIG_NODE_error_union, bang, {*out, rhs}});
    }
    return status;
}

ZigParseStatus zig_parse_keyword_paren_expr(const ZigExprRules *rules, ZigTokenTag keyword, ZigNodeIndex *out) {
    ZigParseState *parser = rules->parser;
    *out = ZIG_INDEX_NONE;
    if (current(parser) != keyword) return ZIG_PARSE_OK;
    parser->cursor++;
    ZigTokenIndex unused;
    if (!zig_parse_expect_token(parser, ZIG_TOKEN_l_paren, &unused)) return ZIG_PARSE_INVALID;
    ZigParseStatus status = required_expr(rules, out);
    if (status != ZIG_PARSE_OK) return status;
    return zig_parse_expect_token(parser, ZIG_TOKEN_r_paren, &unused) ? ZIG_PARSE_OK : ZIG_PARSE_INVALID;
}

static ZigParseStatus pointer_align(const ZigExprRules *rules, ZigPtrModifiers *out) {
    ZigParseState *parser = rules->parser;
    if (out->align != ZIG_INDEX_NONE) warn(parser, ZIG_ERROR_extra_align_qualifier, parser->cursor);
    parser->cursor++;
    ZigTokenIndex unused;
    if (!zig_parse_expect_token(parser, ZIG_TOKEN_l_paren, &unused)) return ZIG_PARSE_INVALID;
    ZigParseStatus status = required_expr(rules, &out->align);
    if (status != ZIG_PARSE_OK) return status;
    if (current(parser) == ZIG_TOKEN_colon) {
        parser->cursor++;
        status = required_expr(rules, &out->bit_start);
        if (status != ZIG_PARSE_OK) return status;
        if (!zig_parse_expect_token(parser, ZIG_TOKEN_colon, &unused)) return ZIG_PARSE_INVALID;
        status = required_expr(rules, &out->bit_end);
        if (status != ZIG_PARSE_OK) return status;
    }
    return zig_parse_expect_token(parser, ZIG_TOKEN_r_paren, &unused) ? ZIG_PARSE_OK : ZIG_PARSE_INVALID;
}

static void qualifier(ZigParseState *parser, bool *seen, ZigErrorTag duplicate) {
    if (*seen) warn(parser, duplicate, parser->cursor);
    *seen = true;
    parser->cursor++;
}

static ZigParseStatus pointer_modifiers(const ZigExprRules *rules, ZigPtrModifiers *out) {
    ZigParseState *parser = rules->parser;
    *out = (ZigPtrModifiers){ZIG_INDEX_NONE, ZIG_INDEX_NONE, ZIG_INDEX_NONE, ZIG_INDEX_NONE};
    bool saw_const = false, saw_volatile = false, saw_allowzero = false;
    for (;;) {
        ZigParseStatus status;
        switch (current(parser)) {
            case ZIG_TOKEN_keyword_align:
                status = pointer_align(rules, out);
                if (status != ZIG_PARSE_OK) return status;
                break;
            case ZIG_TOKEN_keyword_const:
                qualifier(parser, &saw_const, ZIG_ERROR_extra_const_qualifier);
                break;
            case ZIG_TOKEN_keyword_volatile:
                qualifier(parser, &saw_volatile, ZIG_ERROR_extra_volatile_qualifier);
                break;
            case ZIG_TOKEN_keyword_allowzero:
                qualifier(parser, &saw_allowzero, ZIG_ERROR_extra_allowzero_qualifier);
                break;
            case ZIG_TOKEN_keyword_addrspace:
                if (out->addrspace != ZIG_INDEX_NONE) warn(parser, ZIG_ERROR_extra_addrspace_qualifier, parser->cursor);
                status = zig_parse_keyword_paren_expr(rules, ZIG_TOKEN_keyword_addrspace, &out->addrspace);
                if (status != ZIG_PARSE_OK) return status;
                break;
            default: return ZIG_PARSE_OK;
        }
    }
}

static ZigParseStatus pointer_child(const ZigExprRules *rules, ZigTokenIndex token, ZigNodeIndex sentinel,
                                     bool single, bool doubled, ZigNodeIndex *out) {
    ZigParseState *parser = rules->parser;
    ZigPtrModifiers modifiers;
    ZigParseStatus status = pointer_modifiers(rules, &modifiers);
    if (status != ZIG_PARSE_OK) return status;
    ZigNodeIndex child;
    status = required_type(rules, &child);
    if (status != ZIG_PARSE_OK) return status;
    if (!single && modifiers.bit_start != ZIG_INDEX_NONE) {
        warn(parser, ZIG_ERROR_invalid_bit_range, parser->nodes.items[modifiers.bit_start].main_token);
    }
    ZigNodeIndex ptr = zig_parse_add_pointer(parser, token, sentinel, modifiers, child, single);
    *out = doubled ? zig_parse_add_node(parser, (ZigAstNode){ZIG_NODE_ptr_type_aligned, token, {ZIG_INDEX_NONE, ptr}}) : ptr;
    return ZIG_PARSE_OK;
}

static bool array_child_modifier(ZigTokenTag tag) {
    return tag == ZIG_TOKEN_keyword_align || tag == ZIG_TOKEN_keyword_const || tag == ZIG_TOKEN_keyword_volatile ||
           tag == ZIG_TOKEN_keyword_allowzero || tag == ZIG_TOKEN_keyword_addrspace;
}

static ZigParseStatus bracket_type(const ZigExprRules *rules, ZigNodeIndex *out) {
    ZigParseState *parser = rules->parser;
    ZigTokenIndex token = parser->cursor++, close;
    ZigNodeIndex length = ZIG_INDEX_NONE, sentinel = ZIG_INDEX_NONE;
    ZigParseStatus status;
    if (current(parser) == ZIG_TOKEN_asterisk) {
        parser->cursor++;
        if (current(parser) == ZIG_TOKEN_identifier) {
            ZigTokenIndex ident = parser->cursor;
            size_t start = parser->tokens[ident].start, end = parser->tokens[ident + 1].start;
            StrView text = sv_sub(parser->source, start, end - start);
            while (text.len && zig_parse_whitespace(text.ptr[text.len - 1])) text.len--;
            if (sv_eq_cstr(text, "c")) parser->cursor++;
        } else if (current(parser) == ZIG_TOKEN_colon) {
            parser->cursor++;
            status = required_expr(rules, &sentinel);
            if (status != ZIG_PARSE_OK) return status;
        }
    } else {
        status = zig_parse_expression(rules, &length);
        if (status != ZIG_PARSE_OK) return status;
        if (current(parser) == ZIG_TOKEN_colon) {
            parser->cursor++;
            status = required_expr(rules, &sentinel);
            if (status != ZIG_PARSE_OK) return status;
        }
    }
    if (!zig_parse_expect_token(parser, ZIG_TOKEN_r_bracket, &close)) return ZIG_PARSE_INVALID;
    if (length == ZIG_INDEX_NONE) return pointer_child(rules, token, sentinel, false, false, out);
    if (array_child_modifier(current(parser))) return expected(parser, ZIG_ERROR_ptr_mod_on_array_child_type);
    ZigNodeIndex child;
    status = required_type(rules, &child);
    if (status != ZIG_PARSE_OK) return status;
    ZigNodeTag tag = ZIG_NODE_array_type;
    if (sentinel != ZIG_INDEX_NONE) {
        const uint32_t extra[] = {sentinel, child};
        child = zig_parse_append_extra(parser, extra, 2).start;
        tag = ZIG_NODE_array_type_sentinel;
    }
    *out = zig_parse_add_node(parser, (ZigAstNode){tag, token, {length, child}});
    return ZIG_PARSE_OK;
}

static ZigParseStatus type_inner(const ZigExprRules *rules, ZigNodeIndex *out) {
    ZigParseState *parser = rules->parser;
    ZigTokenIndex token = parser->cursor;
    ZigTokenTag tag = current(parser);
    switch (tag) {
        case ZIG_TOKEN_question_mark:
        case ZIG_TOKEN_keyword_anyframe: {
            bool anyframe = tag == ZIG_TOKEN_keyword_anyframe;
            if (anyframe && token_tag(parser, token + 1) != ZIG_TOKEN_arrow)
                return zig_parse_error_union(rules, out);
            parser->cursor += anyframe ? 2u : 1u;
            ZigNodeIndex child;
            ZigParseStatus status = required_type(rules, &child);
            if (status == ZIG_PARSE_OK) {
                ZigAstNode node = anyframe ? (ZigAstNode){ZIG_NODE_anyframe_type, token, {token + 1, child}}
                    : (ZigAstNode){ZIG_NODE_optional_type, token, {child, 0xAAAAAAAAu}};
                *out = zig_parse_add_node(parser, node);
            }
            return status;
        }
        case ZIG_TOKEN_asterisk:
        case ZIG_TOKEN_asterisk_asterisk:
            parser->cursor++;
            return pointer_child(rules, token, ZIG_INDEX_NONE, true, tag == ZIG_TOKEN_asterisk_asterisk, out);
        case ZIG_TOKEN_l_bracket: return bracket_type(rules, out);
        default: return zig_parse_error_union(rules, out);
    }
}

ZigParseStatus zig_parse_type_expression(const ZigExprRules *rules, ZigNodeIndex *out) {
    ZigParseState *parser = rules->parser;
    if (!zig_parse_enter(parser)) return ZIG_PARSE_TOO_DEEP;
    ZigParseStatus status = type_inner(rules, out);
    parser->depth--;
    return status;
}

static bool eat(ZigParseState *parser, ZigTokenTag tag) {
    if (current(parser) != tag) return false;
    parser->cursor++;
    return true;
}

static bool expect_delimiter(ZigParseState *parser, ZigTokenTag tag) {
    ZigTokenIndex unused;
    return zig_parse_expect_token(parser, tag, &unused);
}

static ZigParseStatus condition_prefix(const ZigExprRules *rules, ZigNodeIndex *condition) {
    ZigParseState *parser = rules->parser;
    if (!expect_delimiter(parser, ZIG_TOKEN_l_paren)) return ZIG_PARSE_INVALID;
    ZigParseStatus status = required_expr(rules, condition);
    if (status != ZIG_PARSE_OK) return status;
    ZigTokenIndex ignored;
    return expect_delimiter(parser, ZIG_TOKEN_r_paren) && zig_parse_payload(parser, ZIG_PAYLOAD_POINTER, &ignored)
        ? ZIG_PARSE_OK : ZIG_PARSE_INVALID;
}

static ZigParseStatus body_expr(const ZigExprRules *rules, bool type, ZigNodeIndex *out) {
    return type ? required_type(rules, out) : required_expr(rules, out);
}

ZigParseStatus zig_parse_if_expr(const ZigExprRules *rules, bool type, ZigNodeIndex *out) {
    ZigParseState *parser = rules->parser;
    ZigTokenIndex token = parser->cursor;
    *out = ZIG_INDEX_NONE;
    if (!eat(parser, ZIG_TOKEN_keyword_if)) return ZIG_PARSE_OK;
    ZigNodeIndex condition, then_expr;
    ZigParseStatus status = condition_prefix(rules, &condition);
    if (status != ZIG_PARSE_OK) return status;
    status = body_expr(rules, type, &then_expr);
    if (status != ZIG_PARSE_OK) return status;
    if (!eat(parser, ZIG_TOKEN_keyword_else)) {
        *out = zig_parse_add_node(parser, (ZigAstNode){ZIG_NODE_if_simple, token, {condition, then_expr}});
        return ZIG_PARSE_OK;
    }
    ZigTokenIndex payload;
    if (!zig_parse_payload(parser, ZIG_PAYLOAD_SIMPLE, &payload)) return ZIG_PARSE_INVALID;
    ZigNodeIndex else_expr;
    status = body_expr(rules, type, &else_expr);
    if (status == ZIG_PARSE_OK) {
        const uint32_t extra[] = {then_expr, else_expr};
        ZigExtraIndex slot = zig_parse_append_extra(parser, extra, 2).start;
        *out = zig_parse_add_node(parser, (ZigAstNode){ZIG_NODE_if_, token, {condition, slot}});
    }
    return status;
}

ZigParseStatus zig_parse_for_prefix(const ZigExprRules *rules, size_t *inputs) {
    ZigParseState *parser = rules->parser;
    size_t start = parser->scratch.len;
    if (!expect_delimiter(parser, ZIG_TOKEN_l_paren)) return ZIG_PARSE_INVALID;
    do {
        ZigNodeIndex input;
        ZigParseStatus status = required_expr(rules, &input);
        if (status != ZIG_PARSE_OK) return status;
        ZigTokenIndex ellipsis = parser->cursor;
        if (eat(parser, ZIG_TOKEN_ellipsis2)) {
            ZigNodeIndex end;
            status = zig_parse_expression(rules, &end);
            if (status != ZIG_PARSE_OK) return status;
            input = zig_parse_add_node(parser, (ZigAstNode){ZIG_NODE_for_range, ellipsis, {input, end}});
        }
        zig_parse_scratch_push(parser, input);
        ZigTokenTag next = current(parser);
        if (next == ZIG_TOKEN_comma) {
            parser->cursor++;
        } else if (next == ZIG_TOKEN_colon || next == ZIG_TOKEN_r_brace || next == ZIG_TOKEN_r_bracket) {
            expect_delimiter(parser, ZIG_TOKEN_r_paren);
            return ZIG_PARSE_INVALID;
        } else if (next != ZIG_TOKEN_r_paren) {
            warn(parser, ZIG_ERROR_expected_comma_after_for_operand, parser->cursor);
        }
    } while (!eat(parser, ZIG_TOKEN_r_paren));

    *inputs = parser->scratch.len - start;
    if (!eat(parser, ZIG_TOKEN_pipe)) {
        warn(parser, ZIG_ERROR_expected_loop_payload, parser->cursor);
        return ZIG_PARSE_OK;
    }
    size_t captures = 0;
    do {
        eat(parser, ZIG_TOKEN_asterisk);
        ZigTokenIndex identifier;
        if (!zig_parse_expect_token(parser, ZIG_TOKEN_identifier, &identifier)) return ZIG_PARSE_INVALID;
        if (++captures == *inputs + 1) warn(parser, ZIG_ERROR_extra_for_capture, identifier);
        if (!eat(parser, ZIG_TOKEN_comma) && current(parser) != ZIG_TOKEN_pipe)
            warn(parser, ZIG_ERROR_expected_comma_after_capture, parser->cursor);
    } while (!eat(parser, ZIG_TOKEN_pipe));
    if (captures < *inputs) {
        ZigNodeIndex input = parser->scratch.items[parser->scratch.len - captures];
        warn(parser, ZIG_ERROR_for_input_not_captured, parser->nodes.items[input].main_token);
    }
    return ZIG_PARSE_OK;
}

ZigParseStatus zig_parse_for_expr(const ZigExprRules *rules, bool type, ZigNodeIndex *out) {
    ZigParseState *parser = rules->parser;
    ZigTokenIndex token = parser->cursor;
    *out = ZIG_INDEX_NONE;
    if (!eat(parser, ZIG_TOKEN_keyword_for)) return ZIG_PARSE_OK;
    size_t top = parser->scratch.len, inputs;
    ZigParseStatus status = zig_parse_for_prefix(rules, &inputs);
    if (status != ZIG_PARSE_OK) goto done;
    ZigNodeIndex then_expr;
    status = body_expr(rules, type, &then_expr);
    if (status != ZIG_PARSE_OK) goto done;
    bool has_else = eat(parser, ZIG_TOKEN_keyword_else);
    if (!has_else && inputs == 1) {
        *out = zig_parse_add_node(parser, (ZigAstNode){ZIG_NODE_for_simple, token,
                                                       {parser->scratch.items[top], then_expr}});
        goto done;
    }
    zig_parse_scratch_push(parser, then_expr);
    if (has_else) {
        ZigNodeIndex else_expr;
        status = body_expr(rules, type, &else_expr);
        if (status != ZIG_PARSE_OK) goto done;
        zig_parse_scratch_push(parser, else_expr);
    }
    ZigSubRange span = zig_parse_append_extra(parser, parser->scratch.items + top, parser->scratch.len - top);
    uint32_t counts = ((uint32_t)inputs & UINT32_C(0x7fffffff)) | (has_else ? UINT32_C(0x80000000) : 0);
    *out = zig_parse_add_node(parser, (ZigAstNode){ZIG_NODE_for_, token, {span.start, counts}});
done:
    parser->scratch.len = top;
    return status;
}

ZigParseStatus zig_parse_while_continue(const ZigExprRules *rules, ZigNodeIndex *out) {
    ZigParseState *parser = rules->parser;
    *out = ZIG_INDEX_NONE;
    if (!eat(parser, ZIG_TOKEN_colon)) return ZIG_PARSE_OK;
    if (!expect_delimiter(parser, ZIG_TOKEN_l_paren)) return ZIG_PARSE_INVALID;
    ZigParseStatus status = zig_parse_assignment(rules, true, out);
    if (status != ZIG_PARSE_OK) return status;
    if (*out == ZIG_INDEX_NONE) return expected(parser, ZIG_ERROR_expected_expr_or_assignment);
    return expect_delimiter(parser, ZIG_TOKEN_r_paren) ? ZIG_PARSE_OK : ZIG_PARSE_INVALID;
}

ZigNodeIndex zig_parse_while_simple(ZigParseState *parser, ZigTokenIndex token, ZigNodeIndex condition,
                                    ZigNodeIndex continuation, ZigNodeIndex body) {
    if (continuation == ZIG_INDEX_NONE)
        return zig_parse_add_node(parser, (ZigAstNode){ZIG_NODE_while_simple, token, {condition, body}});
    const uint32_t extra[] = {continuation, body};
    ZigExtraIndex slot = zig_parse_append_extra(parser, extra, 2).start;
    return zig_parse_add_node(parser, (ZigAstNode){ZIG_NODE_while_cont, token, {condition, slot}});
}

ZigParseStatus zig_parse_while_expr(const ZigExprRules *rules, bool type, ZigNodeIndex *out) {
    ZigParseState *parser = rules->parser;
    ZigTokenIndex token = parser->cursor;
    *out = ZIG_INDEX_NONE;
    if (!eat(parser, ZIG_TOKEN_keyword_while)) return ZIG_PARSE_OK;
    ZigNodeIndex condition, continuation, then_expr;
    ZigParseStatus status = condition_prefix(rules, &condition);
    if (status != ZIG_PARSE_OK) return status;
    status = zig_parse_while_continue(rules, &continuation);
    if (status != ZIG_PARSE_OK) return status;
    status = body_expr(rules, type, &then_expr);
    if (status != ZIG_PARSE_OK) return status;
    if (!eat(parser, ZIG_TOKEN_keyword_else)) {
        *out = zig_parse_while_simple(parser, token, condition, continuation, then_expr);
        return ZIG_PARSE_OK;
    }
    ZigTokenIndex payload;
    if (!zig_parse_payload(parser, ZIG_PAYLOAD_SIMPLE, &payload)) return ZIG_PARSE_INVALID;
    ZigNodeIndex else_expr;
    status = body_expr(rules, type, &else_expr);
    if (status == ZIG_PARSE_OK) {
        const uint32_t extra[] = {continuation, then_expr, else_expr};
        ZigExtraIndex slot = zig_parse_append_extra(parser, extra, 3).start;
        *out = zig_parse_add_node(parser, (ZigAstNode){ZIG_NODE_while_, token, {condition, slot}});
    }
    return status;
}

static bool field_prefix(ZigParseState *parser) {
    const ZigTokenTag field[] = {ZIG_TOKEN_period, ZIG_TOKEN_identifier, ZIG_TOKEN_equal};
    return zig_parse_eat_tokens(zig_parse_ast_view(parser), &parser->cursor, field, 3) != ZIG_INDEX_NONE;
}

static ZigNodeIndex initializer_node(ZigParseState *parser, ZigTokenIndex brace, ZigNodeIndex type,
                                      bool named, bool comma, size_t top) {
    size_t count = parser->scratch.len - top;
    const ZigNodeIndex *items = count ? parser->scratch.items + top : NULL;
    if (type == ZIG_INDEX_NONE && count <= 2) {
        ZigNodeTag tag = !count ? ZIG_NODE_struct_init_dot_two
            : named ? (comma ? ZIG_NODE_struct_init_dot_two_comma : ZIG_NODE_struct_init_dot_two)
                    : (comma ? ZIG_NODE_array_init_dot_two_comma : ZIG_NODE_array_init_dot_two);
        return zig_parse_add_node(parser, (ZigAstNode){tag, brace,
            {count ? items[0] : ZIG_INDEX_NONE, count == 2 ? items[1] : ZIG_INDEX_NONE}});
    }
    if (type != ZIG_INDEX_NONE && count <= 1) {
        ZigNodeTag tag = !count ? ZIG_NODE_struct_init_one
            : named ? (comma ? ZIG_NODE_struct_init_one_comma : ZIG_NODE_struct_init_one)
                    : (comma ? ZIG_NODE_array_init_one_comma : ZIG_NODE_array_init_one);
        return zig_parse_add_node(parser, (ZigAstNode){tag, brace, {type, count ? items[0] : ZIG_INDEX_NONE}});
    }

    ZigSubRange list = zig_parse_append_extra(parser, items, count);
    if (type == ZIG_INDEX_NONE) {
        ZigNodeTag tag = named ? (comma ? ZIG_NODE_struct_init_dot_comma : ZIG_NODE_struct_init_dot)
                               : (comma ? ZIG_NODE_array_init_dot_comma : ZIG_NODE_array_init_dot);
        return zig_parse_add_node(parser, (ZigAstNode){tag, brace, {list.start, list.end}});
    }
    uint32_t range[] = {list.start, list.end};
    ZigExtraIndex extra = zig_parse_append_extra(parser, range, 2).start;
    ZigNodeTag tag = named ? (comma ? ZIG_NODE_struct_init_comma : ZIG_NODE_struct_init)
                           : (comma ? ZIG_NODE_array_init_comma : ZIG_NODE_array_init);
    return zig_parse_add_node(parser, (ZigAstNode){tag, brace, {type, extra}});
}

static ZigParseStatus initializer(const ZigExprRules *rules, ZigTokenIndex brace, ZigNodeIndex type,
                                   ZigNodeIndex *out) {
    ZigParseState *parser = rules->parser;
    size_t top = parser->scratch.len;
    bool named = field_prefix(parser);
    ZigParseStatus status = ZIG_PARSE_OK;
    bool done = !named && eat(parser, ZIG_TOKEN_r_brace);
    while (!done) {
        ZigNodeIndex item;
        status = required_expr(rules, &item);
        if (status != ZIG_PARSE_OK) goto cleanup;
        zig_parse_scratch_push(parser, item);
        if (eat(parser, ZIG_TOKEN_r_brace)) break;
        if (!eat(parser, ZIG_TOKEN_comma)) {
            ZigTokenTag next = current(parser);
            if (next == ZIG_TOKEN_colon || next == ZIG_TOKEN_r_paren || next == ZIG_TOKEN_r_bracket) {
                expect_delimiter(parser, ZIG_TOKEN_r_brace);
                status = ZIG_PARSE_INVALID;
                goto cleanup;
            }
            warn(parser, ZIG_ERROR_expected_comma_after_initializer, parser->cursor);
        }
        done = eat(parser, ZIG_TOKEN_r_brace);
        if (!done && named && !field_prefix(parser)) {
            status = expected(parser, ZIG_ERROR_expected_initializer);
            goto cleanup;
        }
    }
    *out = initializer_node(parser, brace, type, named, token_tag(parser, parser->cursor - 2) == ZIG_TOKEN_comma, top);
cleanup:
    parser->scratch.len = top;
    return status;
}

ZigParseStatus zig_parse_dot_initializer(const ZigExprRules *rules, ZigNodeIndex *out) {
    ZigParseState *parser = rules->parser;
    ZigTokenIndex brace = parser->cursor + 1;
    parser->cursor = brace + 1;
    return initializer(rules, brace, ZIG_INDEX_NONE, out);
}

static ZigParseStatus typed_initializer(const ZigExprRules *rules, ZigNodeIndex *out) {
    ZigParseState *parser = rules->parser;
    ZigParseStatus status = zig_parse_type_expression(rules, out);
    if (status != ZIG_PARSE_OK || *out == ZIG_INDEX_NONE) return status;
    ZigTokenIndex brace = parser->cursor;
    if (!eat(parser, ZIG_TOKEN_l_brace)) return ZIG_PARSE_OK;
    return initializer(rules, brace, *out, out);
}

static ZigParseStatus loop_expression(const ZigExprRules *rules, bool inlined, ZigNodeIndex *out) {
    switch (current(rules->parser)) {
        case ZIG_TOKEN_keyword_for: return zig_parse_for_expr(rules, false, out);
        case ZIG_TOKEN_keyword_while: return zig_parse_while_expr(rules, false, out);
        default: return inlined ? expected(rules->parser, ZIG_ERROR_expected_inlinable)
                                : typed_initializer(rules, out);
    }
}

static ZigParseStatus jump_expression(const ZigExprRules *rules, ZigNodeTag tag, bool label,
                                      bool require_value, ZigNodeIndex *out) {
    ZigParseState *parser = rules->parser;
    ZigTokenIndex token = parser->cursor++;
    ZigTokenIndex label_token = label ? zig_parse_label(parser, false) : ZIG_INDEX_NONE;
    ZigNodeIndex value;
    ZigParseStatus status = require_value ? required_expr(rules, &value) : zig_parse_expression(rules, &value);
    if (status == ZIG_PARSE_OK) {
        ZigAstData data = label ? (ZigAstData){label_token, value} : (ZigAstData){value, 0xAAAAAAAAu};
        *out = zig_parse_add_node(parser, (ZigAstNode){tag, token, data});
    }
    return status;
}

static ZigParseStatus primary(const ZigExprRules *rules, ZigNodeIndex *out) {
    ZigParseState *parser = rules->parser;
    ZigTokenIndex token = parser->cursor;
    switch (current(parser)) {
        case ZIG_TOKEN_keyword_asm: return assembly(rules, out);
        case ZIG_TOKEN_keyword_if: return zig_parse_if_expr(rules, false, out);
        case ZIG_TOKEN_keyword_break: return jump_expression(rules, ZIG_NODE_break_, true, false, out);
        case ZIG_TOKEN_keyword_continue: return jump_expression(rules, ZIG_NODE_continue_, true, false, out);
        case ZIG_TOKEN_keyword_comptime: return jump_expression(rules, ZIG_NODE_comptime_, false, true, out);
        case ZIG_TOKEN_keyword_nosuspend: return jump_expression(rules, ZIG_NODE_nosuspend_, false, true, out);
        case ZIG_TOKEN_keyword_resume: return jump_expression(rules, ZIG_NODE_resume_, false, true, out);
        case ZIG_TOKEN_keyword_return: return jump_expression(rules, ZIG_NODE_return_, false, false, out);
        case ZIG_TOKEN_identifier:
            if (token_tag(parser, token + 1) == ZIG_TOKEN_colon) {
                ZigTokenTag next = token_tag(parser, token + 2);
                if (next == ZIG_TOKEN_keyword_inline) {
                    parser->cursor += 3;
                    return loop_expression(rules, true, out);
                }
                if (next == ZIG_TOKEN_keyword_for || next == ZIG_TOKEN_keyword_while) {
                    parser->cursor += 2;
                    return loop_expression(rules, false, out);
                }
            }
            break;
        case ZIG_TOKEN_keyword_inline:
            parser->cursor++;
            return loop_expression(rules, true, out);
        case ZIG_TOKEN_keyword_for:
        case ZIG_TOKEN_keyword_while: return loop_expression(rules, false, out);
        case ZIG_TOKEN_l_brace: return zig_parse_block(rules, out);
        default: break;
    }
    return typed_initializer(rules, out);
}

static bool list_delimiter(ZigTokenTag tag) {
    return tag == ZIG_TOKEN_colon || tag == ZIG_TOKEN_r_paren || tag == ZIG_TOKEN_r_brace || tag == ZIG_TOKEN_r_bracket;
}

static ZigParseStatus switch_item(const ZigExprRules *rules, ZigNodeIndex *out) {
    ZigParseState *parser = rules->parser;
    ZigParseStatus status = zig_parse_expression(rules, out);
    if (status != ZIG_PARSE_OK || *out == ZIG_INDEX_NONE) return status;
    ZigTokenIndex token = parser->cursor;
    if (eat(parser, ZIG_TOKEN_ellipsis3)) {
        ZigNodeIndex end;
        status = required_expr(rules, &end);
        if (status == ZIG_PARSE_OK) *out = zig_parse_add_node(parser, (ZigAstNode){ZIG_NODE_switch_range, token, {*out, end}});
    }
    return status;
}

static ZigParseStatus switch_prong(const ZigExprRules *rules, ZigNodeIndex *out) {
    ZigParseState *parser = rules->parser;
    size_t top = parser->scratch.len;
    bool inlined = eat(parser, ZIG_TOKEN_keyword_inline);
    ZigParseStatus status = ZIG_PARSE_OK;
    *out = ZIG_INDEX_NONE;
    if (!eat(parser, ZIG_TOKEN_keyword_else)) {
        do {
            ZigNodeIndex item;
            status = switch_item(rules, &item);
            if (status != ZIG_PARSE_OK) goto done;
            if (item == ZIG_INDEX_NONE) break;
            zig_parse_scratch_push(parser, item);
        } while (eat(parser, ZIG_TOKEN_comma));
        if (top == parser->scratch.len) {
            if (inlined) parser->cursor--;
            goto done;
        }
    }
    ZigTokenIndex arrow, payload;
    if (!zig_parse_expect_token(parser, ZIG_TOKEN_equal_angle_bracket_right, &arrow) ||
        !zig_parse_payload(parser, ZIG_PAYLOAD_POINTER_INDEX, &payload)) {
        status = ZIG_PARSE_INVALID;
        goto done;
    }
    size_t count = parser->scratch.len - top;
    ZigNodeTag tag;
    uint32_t first;
    if (count <= 1) {
        tag = inlined ? ZIG_NODE_switch_case_inline_one : ZIG_NODE_switch_case_one;
        first = count ? parser->scratch.items[top] : ZIG_INDEX_NONE;
    } else {
        tag = inlined ? ZIG_NODE_switch_case_inline : ZIG_NODE_switch_case;
        ZigSubRange span = zig_parse_append_extra(parser, parser->scratch.items + top, count);
        uint32_t range[] = {span.start, span.end};
        first = zig_parse_append_extra(parser, range, 2).start;
    }
    ZigNodeIndex target;
    status = zig_parse_assignment(rules, false, &target);
    if (status == ZIG_PARSE_OK) {
        if (target == ZIG_INDEX_NONE) status = expected(parser, ZIG_ERROR_expected_expr_or_assignment);
        else *out = zig_parse_add_node(parser, (ZigAstNode){tag, arrow, {first, target}});
    }
done:
    parser->scratch.len = top;
    return status;
}

ZigParseStatus zig_parse_switch(const ZigExprRules *rules, bool labeled, ZigNodeIndex *out) {
    ZigParseState *parser = rules->parser;
    *out = ZIG_INDEX_NONE;
    ZigTokenIndex token = parser->cursor;
    if (!eat(parser, ZIG_TOKEN_keyword_switch)) return ZIG_PARSE_OK;
    if (labeled) token -= 2;
    if (!expect_delimiter(parser, ZIG_TOKEN_l_paren)) return ZIG_PARSE_INVALID;
    ZigNodeIndex condition;
    ZigParseStatus status = required_expr(rules, &condition);
    if (status != ZIG_PARSE_OK) return status;
    if (!expect_delimiter(parser, ZIG_TOKEN_r_paren) || !expect_delimiter(parser, ZIG_TOKEN_l_brace))
        return ZIG_PARSE_INVALID;
    size_t top = parser->scratch.len;
    for (;;) {
        ZigNodeIndex prong;
        status = switch_prong(rules, &prong);
        if (status != ZIG_PARSE_OK || prong == ZIG_INDEX_NONE) break;
        zig_parse_scratch_push(parser, prong);
        if (!eat(parser, ZIG_TOKEN_comma)) {
            if (list_delimiter(current(parser))) break;
            warn(parser, ZIG_ERROR_expected_comma_after_switch_prong, parser->cursor);
        }
    }
    ZigSubRange cases = {0};
    if (status == ZIG_PARSE_OK) {
        size_t count = parser->scratch.len - top;
        cases = zig_parse_append_extra(parser, count ? parser->scratch.items + top : NULL, count);
    }
    parser->scratch.len = top;
    if (status != ZIG_PARSE_OK) return status;
    bool trailing = token_tag(parser, parser->cursor - 1) == ZIG_TOKEN_comma;
    if (!expect_delimiter(parser, ZIG_TOKEN_r_brace)) return ZIG_PARSE_INVALID;
    uint32_t range[] = {cases.start, cases.end};
    ZigExtraIndex extra = zig_parse_append_extra(parser, range, 2).start;
    ZigNodeTag tag = trailing ? ZIG_NODE_switch_comma : ZIG_NODE_switch_;
    *out = zig_parse_add_node(parser, (ZigAstNode){tag, token, {condition, extra}});
    return ZIG_PARSE_OK;
}

static ZigParseStatus assembly_operand(const ZigExprRules *rules, bool output, ZigNodeIndex *out) {
    ZigParseState *parser = rules->parser;
    *out = ZIG_INDEX_NONE;
    if (!eat(parser, ZIG_TOKEN_l_bracket)) return ZIG_PARSE_OK;
    ZigTokenIndex name, end;
    if (!zig_parse_expect_token(parser, ZIG_TOKEN_identifier, &name) ||
        !expect_delimiter(parser, ZIG_TOKEN_r_bracket) || !expect_delimiter(parser, ZIG_TOKEN_string_literal) ||
        !expect_delimiter(parser, ZIG_TOKEN_l_paren)) return ZIG_PARSE_INVALID;

    ZigParseStatus status = ZIG_PARSE_OK;
    ZigNodeIndex operand = ZIG_INDEX_NONE;
    if (!output) status = required_expr(rules, &operand);
    else if (eat(parser, ZIG_TOKEN_arrow)) status = required_type(rules, &operand);
    else if (!expect_delimiter(parser, ZIG_TOKEN_identifier)) return ZIG_PARSE_INVALID;
    if (status != ZIG_PARSE_OK) return status;
    if (!zig_parse_expect_token(parser, ZIG_TOKEN_r_paren, &end)) return ZIG_PARSE_INVALID;
    ZigNodeTag tag = output ? ZIG_NODE_asm_output : ZIG_NODE_asm_input;
    *out = zig_parse_add_node(parser, (ZigAstNode){tag, name, {operand, end}});
    return ZIG_PARSE_OK;
}

static ZigParseStatus assembly_operands(const ZigExprRules *rules, bool output) {
    ZigParseState *parser = rules->parser;
    for (;;) {
        ZigNodeIndex operand;
        ZigParseStatus status = assembly_operand(rules, output, &operand);
        if (status != ZIG_PARSE_OK || operand == ZIG_INDEX_NONE) return status;
        zig_parse_scratch_push(parser, operand);
        if (eat(parser, ZIG_TOKEN_comma)) continue;
        if (list_delimiter(current(parser))) return ZIG_PARSE_OK;
        ZigAstError warning = {.tag = ZIG_ERROR_expected_token, .token = parser->cursor,
                               .expected_tag = ZIG_TOKEN_comma};
        zig_parse_warn(parser, warning);
    }
}

static ZigParseStatus assembly(const ZigExprRules *rules, ZigNodeIndex *out) {
    ZigParseState *parser = rules->parser;
    ZigTokenIndex token = parser->cursor++;
    eat(parser, ZIG_TOKEN_keyword_volatile);
    if (!expect_delimiter(parser, ZIG_TOKEN_l_paren)) return ZIG_PARSE_INVALID;
    ZigNodeIndex template_expr;
    ZigParseStatus status = required_expr(rules, &template_expr);
    if (status != ZIG_PARSE_OK) return status;
    ZigTokenIndex end = parser->cursor;
    if (eat(parser, ZIG_TOKEN_r_paren)) {
        *out = zig_parse_add_node(parser, (ZigAstNode){ZIG_NODE_asm_simple, token, {template_expr, end}});
        return ZIG_PARSE_OK;
    }
    if (!expect_delimiter(parser, ZIG_TOKEN_colon)) return ZIG_PARSE_INVALID;
    size_t top = parser->scratch.len;
    status = assembly_operands(rules, true);
    if (status != ZIG_PARSE_OK) goto done;
    ZigNodeIndex clobbers = ZIG_INDEX_NONE;
    if (eat(parser, ZIG_TOKEN_colon)) {
        status = assembly_operands(rules, false);
        if (status != ZIG_PARSE_OK) goto done;
        if (eat(parser, ZIG_TOKEN_colon)) {
            status = required_expr(rules, &clobbers);
            if (status != ZIG_PARSE_OK) goto done;
        }
    }
    if (!zig_parse_expect_token(parser, ZIG_TOKEN_r_paren, &end)) {
        status = ZIG_PARSE_INVALID;
        goto done;
    }
    size_t count = parser->scratch.len - top;
    ZigSubRange operands = zig_parse_append_extra(parser, count ? parser->scratch.items + top : NULL, count);
    uint32_t data[] = {operands.start, operands.end, clobbers, end};
    ZigExtraIndex extra = zig_parse_append_extra(parser, data, 4).start;
    *out = zig_parse_add_node(parser, (ZigAstNode){ZIG_NODE_asm_, token, {template_expr, extra}});
done:
    parser->scratch.len = top;
    return status;
}

static ZigParseStatus type_loop(const ZigExprRules *rules, ZigNodeIndex *out) {
    switch (current(rules->parser)) {
        case ZIG_TOKEN_keyword_for: return zig_parse_for_expr(rules, true, out);
        case ZIG_TOKEN_keyword_while: return zig_parse_while_expr(rules, true, out);
        default: return expected(rules->parser, ZIG_ERROR_expected_inlinable);
    }
}

ZigParseStatus zig_parse_block_expr(const ZigExprRules *rules, ZigNodeIndex *out) {
    ZigParseState *parser = rules->parser;
    ZigTokenIndex token = parser->cursor;
    if (current(parser) == ZIG_TOKEN_identifier &&
        token_tag(parser, token + 1) == ZIG_TOKEN_colon &&
        token_tag(parser, token + 2) == ZIG_TOKEN_l_brace) {
        parser->cursor += 2;
    }
    return zig_parse_block(rules, out);
}

static ZigParseStatus labeled_type(const ZigExprRules *rules, ZigNodeIndex *out) {
    ZigParseState *parser = rules->parser;
    ZigTokenIndex token = parser->cursor;
    if (token_tag(parser, token + 1) != ZIG_TOKEN_colon) return ZIG_PARSE_OK;
    switch (token_tag(parser, token + 2)) {
        case ZIG_TOKEN_keyword_inline:
            parser->cursor += 3;
            return type_loop(rules, out);
        case ZIG_TOKEN_keyword_for:
        case ZIG_TOKEN_keyword_while:
            parser->cursor += 2;
            return type_loop(rules, out);
        case ZIG_TOKEN_keyword_switch:
            parser->cursor += 2;
            return zig_parse_switch(rules, true, out);
        case ZIG_TOKEN_l_brace:
            parser->cursor += 2;
            return zig_parse_block(rules, out);
        default: return ZIG_PARSE_OK;
    }
}

static ZigParseStatus grouped_expression(const ZigExprRules *rules, ZigNodeIndex *out) {
    ZigParseState *parser = rules->parser;
    ZigTokenIndex token = parser->cursor++, close;
    ZigNodeIndex value;
    ZigParseStatus status = required_expr(rules, &value);
    if (status != ZIG_PARSE_OK) return status;
    if (!zig_parse_expect_token(parser, ZIG_TOKEN_r_paren, &close)) return ZIG_PARSE_INVALID;
    *out = zig_parse_add_node(parser, (ZigAstNode){ZIG_NODE_grouped_expression, token, {value, close}});
    return ZIG_PARSE_OK;
}

static ZigParseStatus primary_type(const ZigExprRules *rules, ZigNodeIndex *out) {
    ZigParseState *parser = rules->parser;
    *out = zig_parse_primary_leaf(parser);
    if (*out != ZIG_INDEX_NONE) return ZIG_PARSE_OK;
    switch (current(parser)) {
        case ZIG_TOKEN_builtin: return zig_parse_builtin_call(rules, out);
        case ZIG_TOKEN_keyword_fn: return zig_parse_fn_proto(rules, out);
        case ZIG_TOKEN_keyword_if: return zig_parse_if_expr(rules, true, out);
        case ZIG_TOKEN_keyword_switch: return zig_parse_switch(rules, false, out);

        case ZIG_TOKEN_keyword_extern:
        case ZIG_TOKEN_keyword_packed:
            parser->cursor++;
            return container_decl(rules, out);
        case ZIG_TOKEN_keyword_struct:
        case ZIG_TOKEN_keyword_opaque:
        case ZIG_TOKEN_keyword_enum:
        case ZIG_TOKEN_keyword_union: return container_decl(rules, out);

        case ZIG_TOKEN_keyword_comptime: {
            ZigTokenIndex token = parser->cursor++;
            ZigNodeIndex child;
            ZigParseStatus status = required_type(rules, &child);
            if (status == ZIG_PARSE_OK)
                *out = zig_parse_add_node(parser, (ZigAstNode){ZIG_NODE_comptime_, token, {child, 0xAAAAAAAAu}});
            return status;
        }
        case ZIG_TOKEN_identifier: return labeled_type(rules, out);
        case ZIG_TOKEN_keyword_inline:
            parser->cursor++;
            return type_loop(rules, out);
        case ZIG_TOKEN_keyword_for:
        case ZIG_TOKEN_keyword_while: return type_loop(rules, out);
        case ZIG_TOKEN_period:
            if (token_tag(parser, parser->cursor + 1) == ZIG_TOKEN_l_brace)
                return zig_parse_dot_initializer(rules, out);
            return ZIG_PARSE_OK;
        case ZIG_TOKEN_keyword_error:
            return zig_parse_error_expression(parser, out) ? ZIG_PARSE_OK : ZIG_PARSE_INVALID;
        case ZIG_TOKEN_l_paren: return grouped_expression(rules, out);
        default: return ZIG_PARSE_OK;
    }
}


typedef struct ZigParameters {
    ZigNodeIndex single;
    ZigSubRange span;
    bool multi;
} ZigParameters;

static ZigParseStatus parameter_list(const ZigExprRules *rules, ZigParameters *params) {
    ZigParseState *parser = rules->parser;
    ZigTokenIndex delimiter;
    if (!zig_parse_expect_token(parser, ZIG_TOKEN_l_paren, &delimiter)) return ZIG_PARSE_INVALID;

    size_t top = parser->scratch.len;
    ZigParseStatus status = ZIG_PARSE_OK;
    enum { NO_VARARGS, SEEN_VARARGS, NONFINAL_VARARGS } varargs = NO_VARARGS;
    ZigTokenIndex nonfinal = 0;
    while (!eat(parser, ZIG_TOKEN_r_paren)) {
        if (varargs == SEEN_VARARGS) {
            varargs = NONFINAL_VARARGS;
            nonfinal = parser->cursor;
        }

        ZigTokenIndex same_line;
        zig_parse_eat_doc_comments(parser->source, zig_parse_ast_view(parser), &parser->cursor, &same_line);
        if (same_line != ZIG_INDEX_NONE) warn(parser, ZIG_ERROR_same_line_doc_comment, same_line);
        if (zig_parse_parameter_prefix(parser)) {
            ZigNodeIndex param;
            status = required_type(rules, &param);
            if (status != ZIG_PARSE_OK) goto done;
            zig_parse_scratch_push(parser, param);
        } else if (varargs == NO_VARARGS && token_tag(parser, parser->cursor - 1) == ZIG_TOKEN_ellipsis3) {
            varargs = SEEN_VARARGS;
        }

        if (eat(parser, ZIG_TOKEN_comma)) continue;
        if (eat(parser, ZIG_TOKEN_r_paren)) break;
        switch (current(parser)) {
            case ZIG_TOKEN_colon:
            case ZIG_TOKEN_r_brace:
            case ZIG_TOKEN_r_bracket:
                zig_parse_expect_token(parser, ZIG_TOKEN_r_paren, &delimiter);
                status = ZIG_PARSE_INVALID;
                goto done;
            default: warn(parser, ZIG_ERROR_expected_comma_after_param, parser->cursor); break;
        }
    }

    if (varargs == NONFINAL_VARARGS) warn(parser, ZIG_ERROR_varargs_nonfinal, nonfinal);
    size_t count = parser->scratch.len - top;
    *params = (ZigParameters){.single = count == 1 ? parser->scratch.items[top] : ZIG_INDEX_NONE,
                             .multi = count > 1};
    if (params->multi) params->span = zig_parse_append_extra(parser, parser->scratch.items + top, count);

done:
    parser->scratch.len = top;
    return status;
}

ZigParseStatus zig_parse_fn_proto(const ZigExprRules *rules, ZigNodeIndex *out) {
    ZigParseState *parser = rules->parser;
    *out = ZIG_INDEX_NONE;
    ZigTokenIndex token = parser->cursor;
    if (!eat(parser, ZIG_TOKEN_keyword_fn)) return ZIG_PARSE_OK;

    ZigNodeIndex slot = zig_parse_add_node(parser, (ZigAstNode){ZIG_NODE_fn_proto, 0, {0xAAAAAAAAu, 0xAAAAAAAAu}});
    eat(parser, ZIG_TOKEN_identifier);
    ZigParameters params;
    ZigParseStatus status = parameter_list(rules, &params);
    if (status != ZIG_PARSE_OK) goto fail;

    const ZigTokenTag attributes[] = {ZIG_TOKEN_keyword_align, ZIG_TOKEN_keyword_addrspace,
                                     ZIG_TOKEN_keyword_linksection, ZIG_TOKEN_keyword_callconv};
    uint32_t extra[6];
    size_t count = 0;
    if (params.multi) {
        extra[count++] = params.span.start;
        extra[count++] = params.span.end;
    } else {
        extra[count++] = params.single;
    }

    bool has_attributes = false;
    for (size_t i = 0; i < sizeof(attributes) / sizeof(*attributes); i++) {
        ZigNodeIndex attribute;
        status = zig_parse_keyword_paren_expr(rules, attributes[i], &attribute);
        if (status != ZIG_PARSE_OK) goto fail;
        extra[count++] = attribute;
        has_attributes |= attribute != ZIG_INDEX_NONE;
    }

    eat(parser, ZIG_TOKEN_bang);
    ZigNodeIndex return_type;
    status = zig_parse_type_expression(rules, &return_type);
    if (status != ZIG_PARSE_OK) goto fail;
    if (return_type == ZIG_INDEX_NONE) warn(parser, ZIG_ERROR_expected_return_type, parser->cursor);

    ZigNodeTag tag;
    uint32_t first;
    if (has_attributes) {
        tag = params.multi ? ZIG_NODE_fn_proto : ZIG_NODE_fn_proto_one;
        first = zig_parse_append_extra(parser, extra, count).start;
    } else if (params.multi) {
        tag = ZIG_NODE_fn_proto_multi;
        first = zig_parse_append_extra(parser, extra, 2).start;
    } else {
        tag = ZIG_NODE_fn_proto_simple;
        first = params.single;
    }
    parser->nodes.items[slot] = (ZigAstNode){tag, token, {first, return_type}};
    *out = slot;
    return ZIG_PARSE_OK;

fail:
    zig_parse_unreserve_node(parser, slot);
    return status;
}


ZigParseStatus zig_parse_var_decl_proto(const ZigExprRules *rules, ZigNodeIndex *out) {
    ZigParseState *parser = rules->parser;
    *out = ZIG_INDEX_NONE;
    ZigTokenIndex token = parser->cursor;
    if (!eat(parser, ZIG_TOKEN_keyword_const) && !eat(parser, ZIG_TOKEN_keyword_var)) return ZIG_PARSE_OK;

    ZigTokenIndex name;
    if (!zig_parse_expect_token(parser, ZIG_TOKEN_identifier, &name)) return ZIG_PARSE_INVALID;

    uint32_t fields[4] = {ZIG_INDEX_NONE};
    if (eat(parser, ZIG_TOKEN_colon)) {
        ZigParseStatus status = required_type(rules, &fields[0]);
        if (status != ZIG_PARSE_OK) return status;
    }
    const ZigTokenTag attributes[] = {ZIG_TOKEN_keyword_align, ZIG_TOKEN_keyword_addrspace,
                                     ZIG_TOKEN_keyword_linksection};
    for (size_t i = 0; i < sizeof(attributes) / sizeof(*attributes); i++) {
        ZigParseStatus status = zig_parse_keyword_paren_expr(rules, attributes[i], &fields[i + 1]);
        if (status != ZIG_PARSE_OK) return status;
    }

    ZigNodeTag tag;
    uint32_t lhs;
    if (fields[2] != ZIG_INDEX_NONE || fields[3] != ZIG_INDEX_NONE) {
        tag = ZIG_NODE_global_var_decl;
        lhs = zig_parse_append_extra(parser, fields, 4).start;
    } else if (fields[1] == ZIG_INDEX_NONE) {
        tag = ZIG_NODE_simple_var_decl;
        lhs = fields[0];
    } else if (fields[0] == ZIG_INDEX_NONE) {
        tag = ZIG_NODE_aligned_var_decl;
        lhs = fields[1];
    } else {
        tag = ZIG_NODE_local_var_decl;
        lhs = zig_parse_append_extra(parser, fields, 2).start;
    }
    *out = zig_parse_add_node(parser, (ZigAstNode){tag, token, {lhs, ZIG_INDEX_NONE}});
    return ZIG_PARSE_OK;
}

ZigParseStatus zig_parse_global_var_decl(const ZigExprRules *rules, ZigNodeIndex *out) {
    ZigParseState *parser = rules->parser;
    ZigParseStatus status = zig_parse_var_decl_proto(rules, out);
    if (status != ZIG_PARSE_OK || *out == ZIG_INDEX_NONE) return status;

    if (current(parser) == ZIG_TOKEN_equal_equal)
        warn(parser, ZIG_ERROR_wrong_equal_var_decl, parser->cursor);
    if (eat(parser, ZIG_TOKEN_equal) || eat(parser, ZIG_TOKEN_equal_equal)) {
        ZigNodeIndex init;
        status = required_expr(rules, &init);
        if (status != ZIG_PARSE_OK) return status;
        parser->nodes.items[*out].data.rhs = init;
    }

    return zig_parse_expect_semicolon(parser, ZIG_ERROR_expected_semi_after_decl, false)
        ? ZIG_PARSE_OK : ZIG_PARSE_INVALID;
}

ZigParseStatus zig_parse_container_field(const ZigExprRules *rules, ZigNodeIndex *out) {
    ZigParseState *parser = rules->parser;
    eat(parser, ZIG_TOKEN_keyword_comptime);
    ZigTokenIndex token = parser->cursor;
    const ZigTokenTag named[] = {ZIG_TOKEN_identifier, ZIG_TOKEN_colon};
    zig_parse_eat_tokens(zig_parse_ast_view(parser), &parser->cursor, named, 2);

    ZigNodeIndex type, align, value = ZIG_INDEX_NONE;
    ZigParseStatus status = required_type(rules, &type);
    if (status != ZIG_PARSE_OK) return status;
    status = zig_parse_keyword_paren_expr(rules, ZIG_TOKEN_keyword_align, &align);
    if (status != ZIG_PARSE_OK) return status;
    if (eat(parser, ZIG_TOKEN_equal)) {
        status = required_expr(rules, &value);
        if (status != ZIG_PARSE_OK) return status;
    }

    ZigNodeTag tag = ZIG_NODE_container_field_init;
    uint32_t rhs = value;
    if (align != ZIG_INDEX_NONE) {
        tag = ZIG_NODE_container_field_align;
        rhs = align;
        if (value != ZIG_INDEX_NONE) {
            const uint32_t fields[] = {align, value};
            tag = ZIG_NODE_container_field;
            rhs = zig_parse_append_extra(parser, fields, 2).start;
        }
    }
    *out = zig_parse_add_node(parser, (ZigAstNode){tag, token, {type, rhs}});
    return ZIG_PARSE_OK;
}


static bool is_var_decl(ZigNodeTag tag) {
    return tag == ZIG_NODE_simple_var_decl || tag == ZIG_NODE_aligned_var_decl ||
           tag == ZIG_NODE_local_var_decl || tag == ZIG_NODE_global_var_decl;
}

static ZigParseStatus var_decl_statement(const ZigExprRules *rules, ZigTokenIndex comptime, ZigNodeIndex *out) {
    ZigParseState *parser = rules->parser;
    size_t top = parser->scratch.len;
    ZigParseStatus status;
    do {
        ZigNodeIndex lhs;
        status = zig_parse_var_decl_proto(rules, &lhs);
        if (status != ZIG_PARSE_OK) goto done;
        if (lhs == ZIG_INDEX_NONE) {
            status = zig_parse_expression(rules, &lhs);
            if (status != ZIG_PARSE_OK) goto done;
            if (lhs == ZIG_INDEX_NONE) {
                status = expected(parser, parser->scratch.len == top
                    ? ZIG_ERROR_expected_statement : ZIG_ERROR_expected_expr_or_var_decl);
                goto done;
            }
        }
        zig_parse_scratch_push(parser, lhs);
    } while (eat(parser, ZIG_TOKEN_comma));

    size_t count = parser->scratch.len - top;
    ZigNodeIndex lhs = parser->scratch.items[top];
    bool declaration = count == 1 && is_var_decl(parser->nodes.items[lhs].tag);
    ZigTokenIndex equal = parser->cursor;
    if (!eat(parser, ZIG_TOKEN_equal)) {
        if (count == 1 && !declaration) {
            status = zig_parse_finish_assignment(rules, lhs, true, out);
            if (status != ZIG_PARSE_OK) goto done;
            zig_parse_expect_semicolon(parser, ZIG_ERROR_expected_semi_after_stmt, true);
            goto wrap;
        }
        if (!eat(parser, ZIG_TOKEN_equal_equal)) {
            zig_parse_expect_token(parser, ZIG_TOKEN_equal, &equal);
            status = ZIG_PARSE_INVALID;
            goto done;
        }
        warn(parser, ZIG_ERROR_wrong_equal_var_decl, equal);
    }

    ZigNodeIndex rhs;
    status = required_expr(rules, &rhs);
    if (status != ZIG_PARSE_OK) goto done;
    zig_parse_expect_semicolon(parser, ZIG_ERROR_expected_semi_after_stmt, true);
    if (declaration) {
        parser->nodes.items[lhs].data.rhs = rhs;
        *out = lhs;
        goto done;
    }
    if (count > 1) {
        uint32_t length = (uint32_t)count;
        ZigExtraIndex extra = zig_parse_append_extra(parser, &length, 1).start;
        zig_parse_append_extra(parser, parser->scratch.items + top, count);
        *out = zig_parse_add_node(parser, (ZigAstNode){ZIG_NODE_assign_destructure, equal, {extra, rhs}});
        goto done;
    }
    *out = zig_parse_add_node(parser, (ZigAstNode){ZIG_NODE_assign, equal, {lhs, rhs}});

wrap:
    if (comptime != ZIG_INDEX_NONE)
        *out = zig_parse_add_node(parser, (ZigAstNode){ZIG_NODE_comptime_, comptime, {*out, 0xAAAAAAAAu}});
done:
    parser->scratch.len = top;
    return status;
}

static ZigParseStatus assignment_statement(const ZigExprRules *rules, ZigNodeIndex *out) {
    ZigParseStatus status = zig_parse_assignment(rules, true, out);
    if (status != ZIG_PARSE_OK) return status;
    if (*out == ZIG_INDEX_NONE) return expected(rules->parser, ZIG_ERROR_expected_expr_or_assignment);
    zig_parse_expect_semicolon(rules->parser, ZIG_ERROR_expected_semi_after_stmt, true);
    return ZIG_PARSE_OK;
}

static ZigParseStatus statement_body(const ZigExprRules *rules, ZigNodeIndex *body, bool *has_else) {
    ZigParseState *parser = rules->parser;
    *has_else = false;
    ZigParseStatus status = zig_parse_block_expr(rules, body);
    if (status != ZIG_PARSE_OK) return status;
    bool assignment = *body == ZIG_INDEX_NONE;
    if (assignment) {
        status = zig_parse_assignment(rules, true, body);
        if (status != ZIG_PARSE_OK) return status;
        if (*body == ZIG_INDEX_NONE) return expected(parser, ZIG_ERROR_expected_block_or_assignment);
        if (eat(parser, ZIG_TOKEN_semicolon)) return ZIG_PARSE_OK;
    }
    *has_else = eat(parser, ZIG_TOKEN_keyword_else);
    if (assignment && !*has_else) warn(parser, ZIG_ERROR_expected_semi_or_else, parser->cursor);
    return ZIG_PARSE_OK;
}

static ZigParseStatus for_statement(const ZigExprRules *rules, ZigTokenIndex token, ZigNodeIndex *out) {
    ZigParseState *parser = rules->parser;
    size_t top = parser->scratch.len, inputs;
    ZigParseStatus status = zig_parse_for_prefix(rules, &inputs);
    if (status != ZIG_PARSE_OK) goto done;
    ZigNodeIndex body;
    bool has_else;
    status = statement_body(rules, &body, &has_else);
    if (status != ZIG_PARSE_OK) goto done;
    if (!has_else && inputs == 1) {
        *out = zig_parse_add_node(parser, (ZigAstNode){ZIG_NODE_for_simple, token,
                                                      {parser->scratch.items[top], body}});
        goto done;
    }
    zig_parse_scratch_push(parser, body);
    if (has_else) {
        ZigNodeIndex fallback;
        status = zig_parse_statement(rules, false, &fallback);
        if (status != ZIG_PARSE_OK) goto done;
        zig_parse_scratch_push(parser, fallback);
    }
    ZigSubRange span = zig_parse_append_extra(parser, parser->scratch.items + top, parser->scratch.len - top);
    uint32_t counts = ((uint32_t)inputs & UINT32_C(0x7fffffff)) | (has_else ? UINT32_C(0x80000000) : 0);
    *out = zig_parse_add_node(parser, (ZigAstNode){ZIG_NODE_for_, token, {span.start, counts}});
done:
    parser->scratch.len = top;
    return status;
}

static ZigParseStatus while_statement(const ZigExprRules *rules, ZigTokenIndex token, ZigNodeIndex *out) {
    ZigParseState *parser = rules->parser;
    ZigNodeIndex condition;
    ZigParseStatus status = condition_prefix(rules, &condition);
    if (status != ZIG_PARSE_OK) return status;
    uint32_t branches[3];
    status = zig_parse_while_continue(rules, &branches[0]);
    if (status != ZIG_PARSE_OK) return status;
    bool has_else;
    status = statement_body(rules, &branches[1], &has_else);
    if (status != ZIG_PARSE_OK) return status;
    if (!has_else) {
        *out = zig_parse_while_simple(parser, token, condition, branches[0], branches[1]);
        return ZIG_PARSE_OK;
    }
    ZigTokenIndex payload;
    if (!zig_parse_payload(parser, ZIG_PAYLOAD_SIMPLE, &payload)) return ZIG_PARSE_INVALID;
    status = zig_parse_statement(rules, false, &branches[2]);
    if (status != ZIG_PARSE_OK) return status;
    ZigExtraIndex extra = zig_parse_append_extra(parser, branches, 3).start;
    *out = zig_parse_add_node(parser, (ZigAstNode){ZIG_NODE_while_, token, {condition, extra}});
    return ZIG_PARSE_OK;
}

static ZigParseStatus labeled_statement(const ZigExprRules *rules, ZigNodeIndex *out) {
    ZigParseState *parser = rules->parser;
    ZigTokenIndex label = zig_parse_label(parser, true);
    ZigParseStatus status = zig_parse_block(rules, out);
    if (status != ZIG_PARSE_OK || *out != ZIG_INDEX_NONE) return status;

    bool inlined = eat(parser, ZIG_TOKEN_keyword_inline);
    ZigTokenIndex token = parser->cursor;
    if (eat(parser, ZIG_TOKEN_keyword_for)) return for_statement(rules, token, out);
    if (eat(parser, ZIG_TOKEN_keyword_while)) return while_statement(rules, token, out);
    if (inlined) return expected(parser, ZIG_ERROR_expected_inlinable);

    status = zig_parse_switch(rules, label != ZIG_INDEX_NONE, out);
    if (status != ZIG_PARSE_OK || *out != ZIG_INDEX_NONE || label == ZIG_INDEX_NONE) return status;

    ZigTokenIndex after_colon = parser->cursor;
    ZigNodeIndex type;
    status = zig_parse_type_expression(rules, &type);
    if (status != ZIG_PARSE_OK) return status;
    if (type != ZIG_INDEX_NONE) {
        const ZigTokenTag attributes[] = {ZIG_TOKEN_keyword_align, ZIG_TOKEN_keyword_addrspace,
                                         ZIG_TOKEN_keyword_linksection};
        bool declaration = false;
        for (size_t i = 0; i < sizeof(attributes) / sizeof(*attributes); i++) {
            ZigNodeIndex attribute;
            status = zig_parse_keyword_paren_expr(rules, attributes[i], &attribute);
            if (status != ZIG_PARSE_OK) return status;
            declaration |= attribute != ZIG_INDEX_NONE;
        }
        if (eat(parser, ZIG_TOKEN_equal)) {
            ZigNodeIndex value;
            status = required_expr(rules, &value);
            if (status != ZIG_PARSE_OK) return status;
            declaration = true;
        }
        if (declaration) {
            warn(parser, ZIG_ERROR_expected_var_const, label);
            return ZIG_PARSE_INVALID;
        }
    }
    warn(parser, ZIG_ERROR_expected_labelable, after_colon);
    return ZIG_PARSE_INVALID;
}

static ZigParseStatus if_statement(const ZigExprRules *rules, ZigNodeIndex *out) {
    ZigParseState *parser = rules->parser;
    ZigTokenIndex token = parser->cursor++, ignored;
    if (!zig_parse_expect_token(parser, ZIG_TOKEN_l_paren, &ignored)) return ZIG_PARSE_INVALID;
    ZigNodeIndex condition;
    ZigParseStatus status = required_expr(rules, &condition);
    if (status != ZIG_PARSE_OK) return status;
    if (!zig_parse_expect_token(parser, ZIG_TOKEN_r_paren, &ignored) ||
        !zig_parse_payload(parser, ZIG_PAYLOAD_POINTER, &ignored)) return ZIG_PARSE_INVALID;

    uint32_t branches[2];
    bool has_else;
    status = statement_body(rules, &branches[0], &has_else);
    if (status != ZIG_PARSE_OK) return status;
    ZigNodeTag tag = ZIG_NODE_if_simple;
    uint32_t rhs = branches[0];
    if (has_else) {
        if (!zig_parse_payload(parser, ZIG_PAYLOAD_SIMPLE, &ignored)) return ZIG_PARSE_INVALID;
        status = zig_parse_statement(rules, false, &branches[1]);
        if (status != ZIG_PARSE_OK) return status;
        tag = ZIG_NODE_if_;
        rhs = zig_parse_append_extra(parser, branches, 2).start;
    }
    *out = zig_parse_add_node(parser, (ZigAstNode){tag, token, {condition, rhs}});
    return ZIG_PARSE_OK;
}

static ZigParseStatus comptime_statement(const ZigExprRules *rules, ZigTokenIndex token,
                                         bool block_level, ZigNodeIndex *out) {
    ZigParseState *parser = rules->parser;
    ZigParseStatus status = zig_parse_block_expr(rules, out);
    if (status != ZIG_PARSE_OK) return status;
    if (*out == ZIG_INDEX_NONE) {
        if (block_level) return var_decl_statement(rules, token, out);
        status = assignment_statement(rules, out);
        if (status != ZIG_PARSE_OK || parser->nodes.items[*out].tag == ZIG_NODE_assign_destructure) return status;
    }
    *out = zig_parse_add_node(parser, (ZigAstNode){ZIG_NODE_comptime_, token, {*out, 0xAAAAAAAAu}});
    return ZIG_PARSE_OK;
}

static ZigParseStatus prefixed_statement(const ZigExprRules *rules, ZigNodeTag tag, ZigNodeIndex *out) {
    ZigParseState *parser = rules->parser;
    ZigTokenIndex token = parser->cursor++;
    ZigTokenIndex payload = ZIG_INDEX_NONE;
    if (tag == ZIG_NODE_errdefer_ && !zig_parse_payload(parser, ZIG_PAYLOAD_SIMPLE, &payload))
        return ZIG_PARSE_INVALID;
    ZigNodeIndex child;
    ZigParseStatus status = zig_parse_block_expr(rules, &child);
    if (status != ZIG_PARSE_OK) return status;
    if (child == ZIG_INDEX_NONE) {
        status = zig_parse_assignment(rules, true, &child);
        if (status != ZIG_PARSE_OK) return status;
        if (child == ZIG_INDEX_NONE) return expected(parser, ZIG_ERROR_expected_block_or_expr);
        zig_parse_expect_semicolon(parser, ZIG_ERROR_expected_semi_after_stmt, true);
    }
    *out = zig_parse_add_node(parser, (ZigAstNode){tag, token,
        {tag == ZIG_NODE_errdefer_ ? payload : child, tag == ZIG_NODE_errdefer_ ? child : 0xAAAAAAAAu}});
    return ZIG_PARSE_OK;
}

static ZigParseStatus statement(const ZigExprRules *rules, bool block_level, ZigNodeIndex *out) {
    ZigParseState *parser = rules->parser;
    ZigTokenIndex token = parser->cursor;
    switch (current(parser)) {
        case ZIG_TOKEN_keyword_comptime:
            parser->cursor++;
            return comptime_statement(rules, token, block_level, out);
        case ZIG_TOKEN_keyword_nosuspend: return prefixed_statement(rules, ZIG_NODE_nosuspend_, out);
        case ZIG_TOKEN_keyword_suspend: return prefixed_statement(rules, ZIG_NODE_suspend_, out);
        case ZIG_TOKEN_keyword_defer:
            if (block_level) return prefixed_statement(rules, ZIG_NODE_defer_, out);
            break;
        case ZIG_TOKEN_keyword_errdefer:
            if (block_level) return prefixed_statement(rules, ZIG_NODE_errdefer_, out);
            break;
        case ZIG_TOKEN_keyword_if: return if_statement(rules, out);
        case ZIG_TOKEN_keyword_enum:
        case ZIG_TOKEN_keyword_struct:
        case ZIG_TOKEN_keyword_union: {
            bool matched;
            ZigParseStatus status = zig_parse_c_style_container(rules, &matched);
            if (status != ZIG_PARSE_OK) return status;
            if (matched) {
                *out = zig_parse_add_node(parser, (ZigAstNode){
                    ZIG_NODE_identifier, token + 1, {0xAAAAAAAAu, 0xAAAAAAAAu}});
                return ZIG_PARSE_OK;
            }
            break;
        }
        default: break;
    }

    ZigParseStatus status = labeled_statement(rules, out);
    if (status != ZIG_PARSE_OK || *out != ZIG_INDEX_NONE) return status;
    return block_level ? var_decl_statement(rules, ZIG_INDEX_NONE, out) : assignment_statement(rules, out);
}

ZigParseStatus zig_parse_statement(const ZigExprRules *rules, bool block_level, ZigNodeIndex *out) {
    if (!zig_parse_enter(rules->parser)) return ZIG_PARSE_TOO_DEEP;
    ZigParseStatus status = statement(rules, block_level, out);
    rules->parser->depth--;
    return status;
}

static ZigSubRange container_span(ZigParseState *parser, ZigContainerMembers members) {
    if (members.count > 2) return (ZigSubRange){members.first, members.second};
    const uint32_t children[] = {members.first, members.second};
    return zig_parse_append_extra(parser, children, members.count);
}

static ZigParseStatus container_decl(const ZigExprRules *rules, ZigNodeIndex *out) {
    ZigParseState *parser = rules->parser;
    ZigTokenIndex token = parser->cursor;
    ZigTokenTag kind = current(parser);
    switch (kind) {
        case ZIG_TOKEN_keyword_opaque:
        case ZIG_TOKEN_keyword_struct:
        case ZIG_TOKEN_keyword_enum:
        case ZIG_TOKEN_keyword_union: parser->cursor++; break;
        default: return expected(parser, ZIG_ERROR_expected_container);
    }

    ZigNodeIndex arg = ZIG_INDEX_NONE;
    bool tagged = false;
    if (kind != ZIG_TOKEN_keyword_opaque && eat(parser, ZIG_TOKEN_l_paren)) {
        tagged = kind == ZIG_TOKEN_keyword_union && eat(parser, ZIG_TOKEN_keyword_enum);
        if (!tagged || eat(parser, ZIG_TOKEN_l_paren)) {
            ZigParseStatus status = required_expr(rules, &arg);
            if (status != ZIG_PARSE_OK) return status;
            if (!expect_delimiter(parser, ZIG_TOKEN_r_paren)) return ZIG_PARSE_INVALID;
        }
        if (tagged && !expect_delimiter(parser, ZIG_TOKEN_r_paren)) return ZIG_PARSE_INVALID;
    }

    if (!expect_delimiter(parser, ZIG_TOKEN_l_brace)) return ZIG_PARSE_INVALID;
    ZigContainerMembers members;
    ZigParseStatus status = zig_parse_container_members(rules, &members);
    if (status != ZIG_PARSE_OK) return status;
    ZigSubRange span;
    if (tagged && arg != ZIG_INDEX_NONE) span = container_span(parser, members);
    if (!expect_delimiter(parser, ZIG_TOKEN_r_brace)) return ZIG_PARSE_INVALID;

    ZigNodeTag tag;
    uint32_t first = members.first, second = members.second;
    if (arg != ZIG_INDEX_NONE) {
        if (!tagged) span = container_span(parser, members);
        const uint32_t range[] = {span.start, span.end};
        first = arg;
        second = zig_parse_append_extra(parser, range, 2).start;
        if (tagged) tag = members.trailing ? ZIG_NODE_tagged_union_enum_tag_trailing : ZIG_NODE_tagged_union_enum_tag;
        else tag = members.trailing ? ZIG_NODE_container_decl_arg_trailing : ZIG_NODE_container_decl_arg;
    } else if (tagged) {
        if (members.count <= 2) tag = members.trailing ? ZIG_NODE_tagged_union_two_trailing : ZIG_NODE_tagged_union_two;
        else tag = members.trailing ? ZIG_NODE_tagged_union_trailing : ZIG_NODE_tagged_union;
    } else {
        if (members.count <= 2) tag = members.trailing ? ZIG_NODE_container_decl_two_trailing : ZIG_NODE_container_decl_two;
        else tag = members.trailing ? ZIG_NODE_container_decl_trailing : ZIG_NODE_container_decl;
    }

    *out = zig_parse_add_node(parser, (ZigAstNode){tag, token, {first, second}});
    return ZIG_PARSE_OK;
}

ZigParseStatus zig_parse_c_style_container(const ZigExprRules *rules, bool *matched) {
    ZigParseState *parser = rules->parser;
    ZigTokenTag kind = current(parser);
    ZigTokenIndex name = parser->cursor + 1;
    *matched = false;
    if ((kind != ZIG_TOKEN_keyword_enum && kind != ZIG_TOKEN_keyword_union && kind != ZIG_TOKEN_keyword_struct) ||
        token_tag(parser, name) != ZIG_TOKEN_identifier) return ZIG_PARSE_OK;

    parser->cursor += 2;
    zig_parse_warn(parser, (ZigAstError){.tag = ZIG_ERROR_c_style_container, .token = name, .expected_tag = kind});
    zig_parse_warn(parser, (ZigAstError){.tag = ZIG_ERROR_zig_style_container, .token = name,
                                        .expected_tag = kind, .is_note = true});
    if (!expect_delimiter(parser, ZIG_TOKEN_l_brace)) return ZIG_PARSE_INVALID;
    ZigContainerMembers members;
    ZigParseStatus status = zig_parse_container_members(rules, &members);
    if (status != ZIG_PARSE_OK) return status;
    if (!expect_delimiter(parser, ZIG_TOKEN_r_brace)) return ZIG_PARSE_INVALID;
    zig_parse_expect_semicolon(parser, ZIG_ERROR_expected_semi_after_decl, true);
    *matched = true;
    return ZIG_PARSE_OK;
}

static ZigParseStatus test_decl(const ZigExprRules *rules, ZigNodeIndex *out) {
    ZigParseState *parser = rules->parser;
    ZigTokenIndex token = parser->cursor++;
    ZigTokenIndex name = ZIG_INDEX_NONE;
    if (current(parser) == ZIG_TOKEN_string_literal || current(parser) == ZIG_TOKEN_identifier)
        name = parser->cursor++;
    ZigNodeIndex block;
    ZigParseStatus status = zig_parse_block(rules, &block);
    if (status != ZIG_PARSE_OK) return status;
    if (block == ZIG_INDEX_NONE) return expected(parser, ZIG_ERROR_expected_block);
    *out = zig_parse_add_node(parser, (ZigAstNode){ZIG_NODE_test_decl, token, {name, block}});
    return ZIG_PARSE_OK;
}

static ZigParseStatus top_level_decl(const ZigExprRules *rules, ZigNodeIndex *out) {
    ZigParseState *parser = rules->parser;
    ZigTokenIndex token = parser->cursor;
    ZigTokenTag modifier = current(parser);
    switch (modifier) {
        case ZIG_TOKEN_keyword_extern:
            parser->cursor++;
            eat(parser, ZIG_TOKEN_string_literal);
            break;
        case ZIG_TOKEN_keyword_export:
        case ZIG_TOKEN_keyword_inline:
        case ZIG_TOKEN_keyword_noinline: parser->cursor++; break;
        default: break;
    }

    ZigNodeIndex proto;
    ZigParseStatus status = zig_parse_fn_proto(rules, &proto);
    if (status != ZIG_PARSE_OK) return status;
    if (proto != ZIG_INDEX_NONE) {
        *out = ZIG_INDEX_NONE;
        if (eat(parser, ZIG_TOKEN_semicolon)) {
            *out = proto;
        } else if (current(parser) != ZIG_TOKEN_l_brace) {
            warn(parser, ZIG_ERROR_expected_semi_or_lbrace, parser->cursor);
        } else if (modifier == ZIG_TOKEN_keyword_extern) {
            warn(parser, ZIG_ERROR_extern_fn_body, token);
        } else {
            ZigNodeIndex slot = zig_parse_add_node(parser, (ZigAstNode){ZIG_NODE_fn_decl, 0, {0xAAAAAAAAu, 0xAAAAAAAAu}});
            ZigNodeIndex block;
            status = zig_parse_block(rules, &block);
            if (status != ZIG_PARSE_OK) {
                zig_parse_unreserve_node(parser, slot);
                return status;
            }
            parser->nodes.items[slot] =
                (ZigAstNode){ZIG_NODE_fn_decl, parser->nodes.items[proto].main_token, {proto, block}};
            *out = slot;
        }
        return ZIG_PARSE_OK;
    }

    if (modifier == ZIG_TOKEN_keyword_inline || modifier == ZIG_TOKEN_keyword_noinline)
        return expected(parser, ZIG_ERROR_expected_fn);
    bool threadlocal = eat(parser, ZIG_TOKEN_keyword_threadlocal);
    status = zig_parse_global_var_decl(rules, out);
    if (status != ZIG_PARSE_OK || *out != ZIG_INDEX_NONE) return status;
    if (threadlocal) return expected(parser, ZIG_ERROR_expected_var_decl);
    if (modifier == ZIG_TOKEN_keyword_extern || modifier == ZIG_TOKEN_keyword_export)
        return expected(parser, ZIG_ERROR_expected_var_decl_or_fn);
    return expected(parser, ZIG_ERROR_expected_pub_item);
}

static ZigTokenTag member_dispatch(const ZigParseState *parser) {
    ZigTokenTag tag = current(parser);
    ZigTokenTag next = token_tag(parser, parser->cursor + 1);
    if (tag == ZIG_TOKEN_keyword_extern &&
        (next == ZIG_TOKEN_keyword_struct || next == ZIG_TOKEN_keyword_union ||
         next == ZIG_TOKEN_keyword_enum || next == ZIG_TOKEN_keyword_opaque)) return next;
    if (tag == ZIG_TOKEN_keyword_inline && (next == ZIG_TOKEN_keyword_for || next == ZIG_TOKEN_keyword_while))
        return next;
    return tag;
}

static void warn_note(ZigParseState *parser, ZigErrorTag tag, ZigTokenIndex token) {
    zig_parse_warn(parser, (ZigAstError){.tag = tag, .token = token, .is_note = true});
}

ZigParseStatus zig_parse_container_members(const ZigExprRules *rules, ZigContainerMembers *out) {
    ZigParseState *parser = rules->parser;
    if (!zig_parse_enter(parser)) return ZIG_PARSE_TOO_DEEP;
    size_t top = parser->scratch.len;
    enum { BEFORE_FIELDS, IN_FIELDS, AFTER_FIELDS, REPORTED_FIELDS } fields = BEFORE_FIELDS;
    ZigNodeIndex intervening_decl = ZIG_INDEX_NONE;
    ZigTokenIndex previous_field = 0;
    bool trailing = false;
    ZigParseStatus status = ZIG_PARSE_OK;

    while (eat(parser, ZIG_TOKEN_container_doc_comment)) {}
    for (;;) {
        ZigTokenIndex same_line;
        ZigTokenIndex doc = zig_parse_eat_doc_comments(parser->source, zig_parse_ast_view(parser),
                                                      &parser->cursor, &same_line);
        if (same_line != ZIG_INDEX_NONE) warn(parser, ZIG_ERROR_same_line_doc_comment, same_line);

        ZigTokenTag tag = member_dispatch(parser);
        bool comptime_block = tag == ZIG_TOKEN_keyword_comptime &&
                              token_tag(parser, parser->cursor + 1) == ZIG_TOKEN_l_brace;
        bool declaration = true;
        ZigNodeIndex node = ZIG_INDEX_NONE;
        switch (tag) {
            case ZIG_TOKEN_eof:
            case ZIG_TOKEN_r_brace:
                if (doc != ZIG_INDEX_NONE) warn(parser, ZIG_ERROR_unattached_doc_comment, doc);
                goto finish;
            case ZIG_TOKEN_keyword_test:
                if (doc != ZIG_INDEX_NONE) warn(parser, ZIG_ERROR_test_doc_comment, doc);
                status = test_decl(rules, &node);
                trailing = false;
                break;
            case ZIG_TOKEN_keyword_pub:
            case ZIG_TOKEN_keyword_const:
            case ZIG_TOKEN_keyword_var:
            case ZIG_TOKEN_keyword_threadlocal:
            case ZIG_TOKEN_keyword_export:
            case ZIG_TOKEN_keyword_extern:
            case ZIG_TOKEN_keyword_inline:
            case ZIG_TOKEN_keyword_noinline:
            case ZIG_TOKEN_keyword_fn:
                eat(parser, ZIG_TOKEN_keyword_pub);
                status = top_level_decl(rules, &node);
                if (status == ZIG_PARSE_INVALID) {
                    zig_parse_recover(parser, true);
                    status = ZIG_PARSE_OK;
                    node = ZIG_INDEX_NONE;
                }
                trailing = token_tag(parser, parser->cursor - 1) == ZIG_TOKEN_semicolon;
                break;
            default:
                declaration = comptime_block;
                if (comptime_block) {
                    if (doc != ZIG_INDEX_NONE) warn(parser, ZIG_ERROR_comptime_doc_comment, doc);
                    ZigTokenIndex token = parser->cursor++;
                    ZigNodeIndex block;
                    status = zig_parse_block(rules, &block);
                    if (status == ZIG_PARSE_OK && block != ZIG_INDEX_NONE)
                        node = zig_parse_add_node(parser, (ZigAstNode){ZIG_NODE_comptime_, token, {block, 0xAAAAAAAAu}});
                    trailing = false;
                }
                break;
        }

        if (declaration) {
            if (status == ZIG_PARSE_INVALID) {
                zig_parse_recover(parser, true);
                status = ZIG_PARSE_OK;
                continue;
            }
            if (status != ZIG_PARSE_OK) goto done;
            if (node != ZIG_INDEX_NONE) {
                if (fields == IN_FIELDS) {
                    fields = AFTER_FIELDS;
                    intervening_decl = node;
                }
                zig_parse_scratch_push(parser, node);
            }
            continue;
        }

        if (tag != ZIG_TOKEN_keyword_comptime) {
            bool matched;
            status = zig_parse_c_style_container(rules, &matched);
            if (status == ZIG_PARSE_TOO_DEEP) goto done;
            if (matched) continue;
        }
        ZigTokenIndex identifier = parser->cursor;
        status = zig_parse_container_field(rules, &node);
        if (status == ZIG_PARSE_INVALID) {
            previous_field = identifier;
            zig_parse_recover(parser, true);
            status = ZIG_PARSE_OK;
            continue;
        }
        if (status != ZIG_PARSE_OK) goto done;
        if (fields == BEFORE_FIELDS) fields = IN_FIELDS;
        else if (fields == AFTER_FIELDS) {
            warn(parser, ZIG_ERROR_decl_between_fields, parser->nodes.items[intervening_decl].main_token);
            warn_note(parser, ZIG_ERROR_previous_field, previous_field);
            warn_note(parser, ZIG_ERROR_next_field, identifier);
            fields = REPORTED_FIELDS;
        }
        zig_parse_scratch_push(parser, node);
        previous_field = identifier;
        if (eat(parser, ZIG_TOKEN_comma)) {
            trailing = true;
            continue;
        }
        if (current(parser) == ZIG_TOKEN_r_brace || current(parser) == ZIG_TOKEN_eof) {
            trailing = false;
            break;
        }
        warn(parser, ZIG_ERROR_expected_comma_after_field, parser->cursor);
        if (tag != ZIG_TOKEN_keyword_comptime && current(parser) == ZIG_TOKEN_semicolon &&
            token_tag(parser, identifier) == ZIG_TOKEN_identifier)
            warn_note(parser, ZIG_ERROR_var_const_decl, identifier);
        zig_parse_recover(parser, true);
    }

finish:;
    size_t count = parser->scratch.len - top;
    *out = (ZigContainerMembers){count, ZIG_INDEX_NONE, ZIG_INDEX_NONE, trailing};
    if (count > 2) {
        ZigSubRange span = zig_parse_append_extra(parser, parser->scratch.items + top, count);
        out->first = span.start;
        out->second = span.end;
    } else {
        if (count >= 1) out->first = parser->scratch.items[top];
        if (count == 2) out->second = parser->scratch.items[top + 1];
    }
done:
    parser->scratch.len = top;
    parser->depth--;
    return status;
}

void zig_parse_root(ZigParseState *parser, bool zon) {
    const ZigExprRules rules = {.parser = parser};
    zig_parse_add_node(parser, (ZigAstNode){ZIG_NODE_root, 0, {0xAAAAAAAAu, 0xAAAAAAAAu}});

    ZigParseStatus status;
    if (zon) {
        ZigNodeIndex node;
        status = required_expr(&rules, &node);
        if (status == ZIG_PARSE_OK) {
            if (current(parser) != ZIG_TOKEN_eof)
                zig_parse_warn(parser, (ZigAstError){.tag = ZIG_ERROR_expected_token, .token = parser->cursor,
                                                    .expected_tag = ZIG_TOKEN_eof});
            parser->nodes.items[0].data.lhs = node;
        }
    } else {
        ZigContainerMembers members;
        status = zig_parse_container_members(&rules, &members);
        if (status == ZIG_PARSE_OK) {
            ZigSubRange span = container_span(parser, members);
            if (current(parser) != ZIG_TOKEN_eof)
                zig_parse_warn(parser, (ZigAstError){.tag = ZIG_ERROR_expected_token, .token = parser->cursor,
                                                    .expected_tag = ZIG_TOKEN_eof});
            parser->nodes.items[0].data.lhs = span.start;
            parser->nodes.items[0].data.rhs = span.end;
        }
    }
    if (status == ZIG_PARSE_TOO_DEEP) zig_parse_nesting_error(parser, zon);
    assert(status != ZIG_PARSE_INVALID || parser->errors.len != 0);
}
