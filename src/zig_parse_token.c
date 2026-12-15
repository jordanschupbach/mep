// Zig parser token input, ported from Zig under the license in zig_ast_core.h.
#include "zig_parse_token.h"

#include "zig_ast_diagnostics.h"
#include "zig_tokenizer.h"

ZigParseTokens zig_parse_collect_tokens(StrView source) {
    ZigParseTokens tokens = ARRAY_INIT;
    // The Zig standard library averages about eight source bytes per token.
    array_reserve(&tokens, source.len / 8 + 1);
    ZigTokenizer tokenizer = zig_tokenizer_init(source.ptr, source.len);
    for (;;) {
        ZigToken raw = zig_tokenizer_next(&tokenizer);
        ZigAstTokenEntry entry = {raw.tag, (ZigByteOffset)raw.start};
        array_push(&tokens, entry);
        if (raw.tag == ZIG_TOKEN_eof) return tokens;
    }
}

ZigOperator zig_parse_binary_operator(ZigTokenTag t) {
    switch (t) {
        case ZIG_TOKEN_keyword_or: return (ZigOperator){10, ZIG_NODE_bool_or, false};
        case ZIG_TOKEN_keyword_and: return (ZigOperator){20, ZIG_NODE_bool_and, false};
        case ZIG_TOKEN_equal_equal: return (ZigOperator){30, ZIG_NODE_equal_equal, true};
        case ZIG_TOKEN_bang_equal: return (ZigOperator){30, ZIG_NODE_bang_equal, true};
        case ZIG_TOKEN_angle_bracket_left: return (ZigOperator){30, ZIG_NODE_less_than, true};
        case ZIG_TOKEN_angle_bracket_right: return (ZigOperator){30, ZIG_NODE_greater_than, true};
        case ZIG_TOKEN_angle_bracket_left_equal: return (ZigOperator){30, ZIG_NODE_less_or_equal, true};
        case ZIG_TOKEN_angle_bracket_right_equal: return (ZigOperator){30, ZIG_NODE_greater_or_equal, true};
        case ZIG_TOKEN_ampersand: return (ZigOperator){40, ZIG_NODE_bit_and, false};
        case ZIG_TOKEN_caret: return (ZigOperator){40, ZIG_NODE_bit_xor, false};
        case ZIG_TOKEN_pipe: return (ZigOperator){40, ZIG_NODE_bit_or, false};
        case ZIG_TOKEN_keyword_orelse: return (ZigOperator){40, ZIG_NODE_orelse_, false};
        case ZIG_TOKEN_keyword_catch: return (ZigOperator){40, ZIG_NODE_catch_, false};
        case ZIG_TOKEN_angle_bracket_angle_bracket_left: return (ZigOperator){50, ZIG_NODE_shl, false};
        case ZIG_TOKEN_angle_bracket_angle_bracket_left_pipe: return (ZigOperator){50, ZIG_NODE_shl_sat, false};
        case ZIG_TOKEN_angle_bracket_angle_bracket_right: return (ZigOperator){50, ZIG_NODE_shr, false};
        case ZIG_TOKEN_plus: return (ZigOperator){60, ZIG_NODE_add, false};
        case ZIG_TOKEN_minus: return (ZigOperator){60, ZIG_NODE_sub, false};
        case ZIG_TOKEN_plus_plus: return (ZigOperator){60, ZIG_NODE_array_cat, false};
        case ZIG_TOKEN_plus_percent: return (ZigOperator){60, ZIG_NODE_add_wrap, false};
        case ZIG_TOKEN_minus_percent: return (ZigOperator){60, ZIG_NODE_sub_wrap, false};
        case ZIG_TOKEN_plus_pipe: return (ZigOperator){60, ZIG_NODE_add_sat, false};
        case ZIG_TOKEN_minus_pipe: return (ZigOperator){60, ZIG_NODE_sub_sat, false};
        case ZIG_TOKEN_pipe_pipe: return (ZigOperator){70, ZIG_NODE_merge_error_sets, false};
        case ZIG_TOKEN_asterisk: return (ZigOperator){70, ZIG_NODE_mul, false};
        case ZIG_TOKEN_slash: return (ZigOperator){70, ZIG_NODE_div, false};
        case ZIG_TOKEN_percent: return (ZigOperator){70, ZIG_NODE_mod, false};
        case ZIG_TOKEN_asterisk_asterisk: return (ZigOperator){70, ZIG_NODE_array_mult, false};
        case ZIG_TOKEN_asterisk_percent: return (ZigOperator){70, ZIG_NODE_mul_wrap, false};
        case ZIG_TOKEN_asterisk_pipe: return (ZigOperator){70, ZIG_NODE_mul_sat, false};
        default: return (ZigOperator){-1, ZIG_NODE_root, false};
    }
}

bool zig_parse_whitespace(char c) {
    // std.ascii.whitespace: ' ', '\t', '\n', '\r', VT, FF
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == 0x0B || c == 0x0C;
}

bool zig_parse_assignment_tag(ZigTokenTag tok, ZigNodeTag *tag) {
    switch (tok) {
        case ZIG_TOKEN_asterisk_equal: *tag = ZIG_NODE_assign_mul; return true;
        case ZIG_TOKEN_slash_equal: *tag = ZIG_NODE_assign_div; return true;
        case ZIG_TOKEN_percent_equal: *tag = ZIG_NODE_assign_mod; return true;
        case ZIG_TOKEN_plus_equal: *tag = ZIG_NODE_assign_add; return true;
        case ZIG_TOKEN_minus_equal: *tag = ZIG_NODE_assign_sub; return true;
        case ZIG_TOKEN_angle_bracket_angle_bracket_left_equal: *tag = ZIG_NODE_assign_shl; return true;
        case ZIG_TOKEN_angle_bracket_angle_bracket_left_pipe_equal: *tag = ZIG_NODE_assign_shl_sat; return true;
        case ZIG_TOKEN_angle_bracket_angle_bracket_right_equal: *tag = ZIG_NODE_assign_shr; return true;
        case ZIG_TOKEN_ampersand_equal: *tag = ZIG_NODE_assign_bit_and; return true;
        case ZIG_TOKEN_caret_equal: *tag = ZIG_NODE_assign_bit_xor; return true;
        case ZIG_TOKEN_pipe_equal: *tag = ZIG_NODE_assign_bit_or; return true;
        case ZIG_TOKEN_asterisk_percent_equal: *tag = ZIG_NODE_assign_mul_wrap; return true;
        case ZIG_TOKEN_plus_percent_equal: *tag = ZIG_NODE_assign_add_wrap; return true;
        case ZIG_TOKEN_minus_percent_equal: *tag = ZIG_NODE_assign_sub_wrap; return true;
        case ZIG_TOKEN_asterisk_pipe_equal: *tag = ZIG_NODE_assign_mul_sat; return true;
        case ZIG_TOKEN_plus_pipe_equal: *tag = ZIG_NODE_assign_add_sat; return true;
        case ZIG_TOKEN_minus_pipe_equal: *tag = ZIG_NODE_assign_sub_sat; return true;
        case ZIG_TOKEN_equal: *tag = ZIG_NODE_assign; return true;
        default: return false;
    }
}

void zig_parse_normalize_error(StrView source, ZigAstView ast, ZigAstError *error) {
    switch (error->tag) {
        case ZIG_ERROR_expected_semi_after_decl:
        case ZIG_ERROR_expected_semi_after_stmt:
        case ZIG_ERROR_expected_comma_after_field:
        case ZIG_ERROR_expected_comma_after_arg:
        case ZIG_ERROR_expected_comma_after_param:
        case ZIG_ERROR_expected_comma_after_initializer:
        case ZIG_ERROR_expected_comma_after_switch_prong:
        case ZIG_ERROR_expected_comma_after_for_operand:
        case ZIG_ERROR_expected_comma_after_capture:
        case ZIG_ERROR_expected_semi_or_else:
        case ZIG_ERROR_expected_semi_or_lbrace:
        case ZIG_ERROR_expected_token:
        case ZIG_ERROR_expected_block:
        case ZIG_ERROR_expected_block_or_assignment:
        case ZIG_ERROR_expected_block_or_expr:
        case ZIG_ERROR_expected_block_or_field:
        case ZIG_ERROR_expected_expr:
        case ZIG_ERROR_expected_expr_or_assignment:
        case ZIG_ERROR_expected_fn:
        case ZIG_ERROR_expected_inlinable:
        case ZIG_ERROR_expected_labelable:
        case ZIG_ERROR_expected_param_list:
        case ZIG_ERROR_expected_prefix_expr:
        case ZIG_ERROR_expected_primary_type_expr:
        case ZIG_ERROR_expected_pub_item:
        case ZIG_ERROR_expected_return_type:
        case ZIG_ERROR_expected_suffix_op:
        case ZIG_ERROR_expected_type_expr:
        case ZIG_ERROR_expected_var_decl:
        case ZIG_ERROR_expected_var_decl_or_fn:
        case ZIG_ERROR_expected_loop_payload:
        case ZIG_ERROR_expected_container:
            if (error->token && !zig_ast_tokens_same_line(source, ast, error->token - 1, error->token)) {
                error->token--;
                error->token_is_prev = true;
            }
            break;
        default: break;
    }
}

ZigTokenIndex zig_parse_eat_token(ZigAstView ast, ZigTokenIndex *cursor, ZigTokenTag tag) {
    return *cursor < ast.token_count && ast.tokens[*cursor].tag == tag ? (*cursor)++ : ZIG_INDEX_NONE;
}

ZigTokenIndex zig_parse_eat_tokens(ZigAstView ast, ZigTokenIndex *cursor, const ZigTokenTag *tags, size_t count) {
    ZigTokenIndex start = *cursor;
    if (start > ast.token_count || count > ast.token_count - start) return ZIG_INDEX_NONE;
    for (size_t i = 0; i < count; i++) {
        if (ast.tokens[start + i].tag != tags[i]) return ZIG_INDEX_NONE;
    }
    *cursor += (ZigTokenIndex)count;
    return start;
}

ZigTokenIndex zig_parse_eat_doc_comments(StrView source, ZigAstView ast, ZigTokenIndex *cursor,
                                         ZigTokenIndex *same_line) {
    *same_line = ZIG_INDEX_NONE;
    ZigTokenIndex first = zig_parse_eat_token(ast, cursor, ZIG_TOKEN_doc_comment);
    if (first == ZIG_INDEX_NONE) return first;
    if (first && zig_ast_tokens_same_line(source, ast, first - 1, first)) {
        *same_line = first;
        first = zig_parse_eat_token(ast, cursor, ZIG_TOKEN_doc_comment);
        if (first == ZIG_INDEX_NONE) return first;
    }
    while (zig_parse_eat_token(ast, cursor, ZIG_TOKEN_doc_comment) != ZIG_INDEX_NONE) {
    }
    return first;
}
