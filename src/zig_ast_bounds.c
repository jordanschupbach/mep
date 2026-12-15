// Zig AST token bounds, ported from Zig under the license in zig_ast_core.h.
#include "zig_ast_metadata.h"

#include <assert.h>

static ZigTokenTag token_tag(ZigAstView ast, ZigTokenIndex token) {
    return ast.tokens[token].tag;
}

static ZigSubRange extra_range(ZigAstView ast, ZigExtraIndex start) {
    return (ZigSubRange){ast.extra[start], ast.extra[start + 1]};
}

static ZigSubRange node_range(ZigAstView ast, ZigNodeIndex node) {
    return (ZigSubRange){ast.nodes[node].data.lhs, ast.nodes[node].data.rhs};
}

bool zig_ast_preceded_by(ZigAstView ast, ZigTokenIndex token, const ZigTokenTag *tags, size_t count) {
    if (count > token) return false;
    for (size_t i = 0; i < count; i++) {
        if (ast.tokens[token - count + i].tag != tags[i]) return false;
    }
    return true;
}

ZigTokenIndex zig_ast_first_token(ZigAstView ast, ZigNodeIndex node) {
    uint32_t end_offset = 0;
    ZigNodeIndex n = node;
    while (true) {
        switch (ast.nodes[n].tag) {
            case ZIG_NODE_root: return 0;

            case ZIG_NODE_test_decl:
            case ZIG_NODE_errdefer_:
            case ZIG_NODE_defer_:
            case ZIG_NODE_bool_not:
            case ZIG_NODE_negation:
            case ZIG_NODE_bit_not:
            case ZIG_NODE_negation_wrap:
            case ZIG_NODE_address_of:
            case ZIG_NODE_try_:
            case ZIG_NODE_optional_type:
            case ZIG_NODE_switch_:
            case ZIG_NODE_switch_comma:
            case ZIG_NODE_if_simple:
            case ZIG_NODE_if_:
            case ZIG_NODE_suspend_:
            case ZIG_NODE_resume_:
            case ZIG_NODE_continue_:
            case ZIG_NODE_break_:
            case ZIG_NODE_return_:
            case ZIG_NODE_anyframe_type:
            case ZIG_NODE_identifier:
            case ZIG_NODE_anyframe_literal:
            case ZIG_NODE_char_literal:
            case ZIG_NODE_number_literal:
            case ZIG_NODE_unreachable_literal:
            case ZIG_NODE_string_literal:
            case ZIG_NODE_multiline_string_literal:
            case ZIG_NODE_grouped_expression:
            case ZIG_NODE_builtin_call_two:
            case ZIG_NODE_builtin_call_two_comma:
            case ZIG_NODE_builtin_call:
            case ZIG_NODE_builtin_call_comma:
            case ZIG_NODE_error_set_decl:
            case ZIG_NODE_comptime_:
            case ZIG_NODE_nosuspend_:
            case ZIG_NODE_asm_simple:
            case ZIG_NODE_asm_:
            case ZIG_NODE_array_type:
            case ZIG_NODE_array_type_sentinel:
            case ZIG_NODE_error_value: return ast.nodes[n].main_token - end_offset;

            case ZIG_NODE_array_init_dot:
            case ZIG_NODE_array_init_dot_comma:
            case ZIG_NODE_array_init_dot_two:
            case ZIG_NODE_array_init_dot_two_comma:
            case ZIG_NODE_struct_init_dot:
            case ZIG_NODE_struct_init_dot_comma:
            case ZIG_NODE_struct_init_dot_two:
            case ZIG_NODE_struct_init_dot_two_comma:
            case ZIG_NODE_enum_literal: return ast.nodes[n].main_token - 1 - end_offset;

            case ZIG_NODE_catch_:
            case ZIG_NODE_equal_equal:
            case ZIG_NODE_bang_equal:
            case ZIG_NODE_less_than:
            case ZIG_NODE_greater_than:
            case ZIG_NODE_less_or_equal:
            case ZIG_NODE_greater_or_equal:
            case ZIG_NODE_assign_mul:
            case ZIG_NODE_assign_div:
            case ZIG_NODE_assign_mod:
            case ZIG_NODE_assign_add:
            case ZIG_NODE_assign_sub:
            case ZIG_NODE_assign_shl:
            case ZIG_NODE_assign_shl_sat:
            case ZIG_NODE_assign_shr:
            case ZIG_NODE_assign_bit_and:
            case ZIG_NODE_assign_bit_xor:
            case ZIG_NODE_assign_bit_or:
            case ZIG_NODE_assign_mul_wrap:
            case ZIG_NODE_assign_add_wrap:
            case ZIG_NODE_assign_sub_wrap:
            case ZIG_NODE_assign_mul_sat:
            case ZIG_NODE_assign_add_sat:
            case ZIG_NODE_assign_sub_sat:
            case ZIG_NODE_assign:
            case ZIG_NODE_merge_error_sets:
            case ZIG_NODE_mul:
            case ZIG_NODE_div:
            case ZIG_NODE_mod:
            case ZIG_NODE_array_mult:
            case ZIG_NODE_mul_wrap:
            case ZIG_NODE_mul_sat:
            case ZIG_NODE_add:
            case ZIG_NODE_sub:
            case ZIG_NODE_array_cat:
            case ZIG_NODE_add_wrap:
            case ZIG_NODE_sub_wrap:
            case ZIG_NODE_add_sat:
            case ZIG_NODE_sub_sat:
            case ZIG_NODE_shl:
            case ZIG_NODE_shl_sat:
            case ZIG_NODE_shr:
            case ZIG_NODE_bit_and:
            case ZIG_NODE_bit_xor:
            case ZIG_NODE_bit_or:
            case ZIG_NODE_orelse_:
            case ZIG_NODE_bool_and:
            case ZIG_NODE_bool_or:
            case ZIG_NODE_slice_open:
            case ZIG_NODE_array_access:
            case ZIG_NODE_array_init_one:
            case ZIG_NODE_array_init_one_comma:
            case ZIG_NODE_switch_range:
            case ZIG_NODE_error_union: n = ast.nodes[n].data.lhs; break;

            case ZIG_NODE_for_range:
            case ZIG_NODE_call_one:
            case ZIG_NODE_call_one_comma:
            case ZIG_NODE_struct_init_one:
            case ZIG_NODE_struct_init_one_comma: n = ast.nodes[n].data.lhs; break;

            case ZIG_NODE_field_access:
            case ZIG_NODE_unwrap_optional: n = ast.nodes[n].data.lhs; break;

            case ZIG_NODE_slice:
            case ZIG_NODE_slice_sentinel:
            case ZIG_NODE_array_init:
            case ZIG_NODE_array_init_comma:
            case ZIG_NODE_struct_init:
            case ZIG_NODE_struct_init_comma:
            case ZIG_NODE_call:
            case ZIG_NODE_call_comma: n = ast.nodes[n].data.lhs; break;

            case ZIG_NODE_deref: n = ast.nodes[n].data.lhs; break;

            case ZIG_NODE_assign_destructure: n = ast.extra[ast.nodes[n].data.lhs + 1]; break;

            case ZIG_NODE_fn_decl:
            case ZIG_NODE_fn_proto_simple:
            case ZIG_NODE_fn_proto_multi:
            case ZIG_NODE_fn_proto_one:
            case ZIG_NODE_fn_proto: {
                ZigTokenIndex i = ast.nodes[n].main_token;  // fn token
                while (i > 0) {
                    i -= 1;
                    switch (token_tag(ast, i)) {
                        case ZIG_TOKEN_keyword_extern:
                        case ZIG_TOKEN_keyword_export:
                        case ZIG_TOKEN_keyword_pub:
                        case ZIG_TOKEN_keyword_inline:
                        case ZIG_TOKEN_keyword_noinline:
                        case ZIG_TOKEN_string_literal: continue;
                        default: return i + 1 - end_offset;
                    }
                }
                return i - end_offset;
            }

            case ZIG_NODE_container_field_init:
            case ZIG_NODE_container_field_align:
            case ZIG_NODE_container_field: {
                const ZigTokenIndex name_token = ast.nodes[n].main_token;
                const bool has_comptime_token = zig_ast_preceded_by(ast, name_token, (const ZigTokenTag[]){ZIG_TOKEN_keyword_comptime}, 1);
                end_offset += has_comptime_token ? 1u : 0u;
                return name_token - end_offset;
            }

            case ZIG_NODE_global_var_decl:
            case ZIG_NODE_local_var_decl:
            case ZIG_NODE_simple_var_decl:
            case ZIG_NODE_aligned_var_decl: {
                ZigTokenIndex i = ast.nodes[n].main_token;  // mut token
                while (i > 0) {
                    i -= 1;
                    switch (token_tag(ast, i)) {
                        case ZIG_TOKEN_keyword_extern:
                        case ZIG_TOKEN_keyword_export:
                        case ZIG_TOKEN_keyword_comptime:
                        case ZIG_TOKEN_keyword_pub:
                        case ZIG_TOKEN_keyword_threadlocal:
                        case ZIG_TOKEN_string_literal: continue;
                        default: return i + 1 - end_offset;
                    }
                }
                return i - end_offset;
            }

            case ZIG_NODE_block:
            case ZIG_NODE_block_semicolon:
            case ZIG_NODE_block_two:
            case ZIG_NODE_block_two_semicolon: {
                // Look for a label.
                const ZigTokenIndex lbrace = ast.nodes[n].main_token;
                if (zig_ast_preceded_by(ast, lbrace, (const ZigTokenTag[]){ZIG_TOKEN_identifier, ZIG_TOKEN_colon}, 2)) end_offset += 2;
                return lbrace - end_offset;
            }

            case ZIG_NODE_container_decl:
            case ZIG_NODE_container_decl_trailing:
            case ZIG_NODE_container_decl_two:
            case ZIG_NODE_container_decl_two_trailing:
            case ZIG_NODE_container_decl_arg:
            case ZIG_NODE_container_decl_arg_trailing:
            case ZIG_NODE_tagged_union:
            case ZIG_NODE_tagged_union_trailing:
            case ZIG_NODE_tagged_union_two:
            case ZIG_NODE_tagged_union_two_trailing:
            case ZIG_NODE_tagged_union_enum_tag:
            case ZIG_NODE_tagged_union_enum_tag_trailing: {
                const ZigTokenIndex main_token = ast.nodes[n].main_token;
                switch (token_tag(ast, main_token == 0 ? 0 : main_token - 1)) {
                    case ZIG_TOKEN_keyword_packed:
                    case ZIG_TOKEN_keyword_extern: end_offset += 1; break;
                    default: break;
                }
                return main_token - end_offset;
            }

            case ZIG_NODE_ptr_type_aligned:
            case ZIG_NODE_ptr_type_sentinel:
            case ZIG_NODE_ptr_type:
            case ZIG_NODE_ptr_type_bit_range: return ast.nodes[n].main_token - end_offset;

            case ZIG_NODE_switch_case_one:
            case ZIG_NODE_switch_case_inline_one:
            case ZIG_NODE_switch_case:
            case ZIG_NODE_switch_case_inline: {
                const ZigNodeTag tag = ast.nodes[n].tag;
                const ZigNodeIndex lhs = ast.nodes[n].data.lhs;
                const bool single = tag == ZIG_NODE_switch_case_one || tag == ZIG_NODE_switch_case_inline_one;
                const bool inlined = tag == ZIG_NODE_switch_case_inline || tag == ZIG_NODE_switch_case_inline_one;
                const ZigSubRange values = single ? (ZigSubRange){0, 0} : extra_range(ast, lhs);
                const bool empty = single ? lhs == ZIG_INDEX_NONE : values.start == values.end;
                const ZigTokenIndex arrow = ast.nodes[n].main_token;
                const ZigNodeIndex first = empty ? ZIG_INDEX_NONE : single ? lhs : ast.extra[values.start];
                if (inlined) return empty ? arrow - 2 : zig_ast_first_token(ast, first) - 1;
                if (empty) return arrow - 1 - end_offset;
                n = first;
                break;
            }

            case ZIG_NODE_asm_output:
            case ZIG_NODE_asm_input:
                assert(token_tag(ast, ast.nodes[n].main_token - 1) == ZIG_TOKEN_l_bracket);
                return ast.nodes[n].main_token - 1 - end_offset;

            case ZIG_NODE_while_simple:
            case ZIG_NODE_while_cont:
            case ZIG_NODE_while_:
            case ZIG_NODE_for_simple:
            case ZIG_NODE_for_: {
                // Look for a label and inline.
                const ZigTokenIndex main_token = ast.nodes[n].main_token;
                ZigTokenIndex result = main_token;
                if (zig_ast_preceded_by(ast, result, (const ZigTokenTag[]){ZIG_TOKEN_keyword_inline}, 1)) result = result - 1;
                if (zig_ast_preceded_by(ast, result, (const ZigTokenTag[]){ZIG_TOKEN_identifier, ZIG_TOKEN_colon}, 2)) result = result - 2;
                return result - end_offset;
            }
            default: assert(false); return 0;
        }
    }
}

ZigTokenIndex zig_ast_last_token(ZigAstView ast, ZigNodeIndex node) {
    ZigNodeIndex n = node;
    uint32_t end_offset = 0;
    while (true) {
        switch (ast.nodes[n].tag) {
            case ZIG_NODE_root: return (ZigTokenIndex)(ast.token_count - 1);

            case ZIG_NODE_bool_not:
            case ZIG_NODE_negation:
            case ZIG_NODE_bit_not:
            case ZIG_NODE_negation_wrap:
            case ZIG_NODE_address_of:
            case ZIG_NODE_try_:
            case ZIG_NODE_optional_type:
            case ZIG_NODE_suspend_:
            case ZIG_NODE_resume_:
            case ZIG_NODE_nosuspend_:
            case ZIG_NODE_comptime_: n = ast.nodes[n].data.lhs; break;

            case ZIG_NODE_catch_:
            case ZIG_NODE_equal_equal:
            case ZIG_NODE_bang_equal:
            case ZIG_NODE_less_than:
            case ZIG_NODE_greater_than:
            case ZIG_NODE_less_or_equal:
            case ZIG_NODE_greater_or_equal:
            case ZIG_NODE_assign_mul:
            case ZIG_NODE_assign_div:
            case ZIG_NODE_assign_mod:
            case ZIG_NODE_assign_add:
            case ZIG_NODE_assign_sub:
            case ZIG_NODE_assign_shl:
            case ZIG_NODE_assign_shl_sat:
            case ZIG_NODE_assign_shr:
            case ZIG_NODE_assign_bit_and:
            case ZIG_NODE_assign_bit_xor:
            case ZIG_NODE_assign_bit_or:
            case ZIG_NODE_assign_mul_wrap:
            case ZIG_NODE_assign_add_wrap:
            case ZIG_NODE_assign_sub_wrap:
            case ZIG_NODE_assign_mul_sat:
            case ZIG_NODE_assign_add_sat:
            case ZIG_NODE_assign_sub_sat:
            case ZIG_NODE_assign:
            case ZIG_NODE_merge_error_sets:
            case ZIG_NODE_mul:
            case ZIG_NODE_div:
            case ZIG_NODE_mod:
            case ZIG_NODE_array_mult:
            case ZIG_NODE_mul_wrap:
            case ZIG_NODE_mul_sat:
            case ZIG_NODE_add:
            case ZIG_NODE_sub:
            case ZIG_NODE_array_cat:
            case ZIG_NODE_add_wrap:
            case ZIG_NODE_sub_wrap:
            case ZIG_NODE_add_sat:
            case ZIG_NODE_sub_sat:
            case ZIG_NODE_shl:
            case ZIG_NODE_shl_sat:
            case ZIG_NODE_shr:
            case ZIG_NODE_bit_and:
            case ZIG_NODE_bit_xor:
            case ZIG_NODE_bit_or:
            case ZIG_NODE_orelse_:
            case ZIG_NODE_bool_and:
            case ZIG_NODE_bool_or:
            case ZIG_NODE_error_union:
            case ZIG_NODE_if_simple:
            case ZIG_NODE_while_simple:
            case ZIG_NODE_for_simple:
            case ZIG_NODE_fn_decl:
            case ZIG_NODE_array_type:
            case ZIG_NODE_switch_range: n = ast.nodes[n].data.rhs; break;

            case ZIG_NODE_test_decl:
            case ZIG_NODE_errdefer_: n = ast.nodes[n].data.rhs; break;
            case ZIG_NODE_defer_: n = ast.nodes[n].data.lhs; break;
            case ZIG_NODE_anyframe_type: n = ast.nodes[n].data.rhs; break;

            case ZIG_NODE_switch_case_one:
            case ZIG_NODE_switch_case_inline_one:
            case ZIG_NODE_ptr_type_aligned:
            case ZIG_NODE_ptr_type_sentinel: n = ast.nodes[n].data.rhs; break;

            case ZIG_NODE_assign_destructure:
            case ZIG_NODE_ptr_type:
            case ZIG_NODE_ptr_type_bit_range:
            case ZIG_NODE_switch_case:
            case ZIG_NODE_switch_case_inline: n = ast.nodes[n].data.rhs; break;

            case ZIG_NODE_fn_proto_simple: n = ast.nodes[n].data.rhs; break;
            case ZIG_NODE_fn_proto_multi:
            case ZIG_NODE_fn_proto_one:
            case ZIG_NODE_fn_proto: n = ast.nodes[n].data.rhs; break;

            case ZIG_NODE_for_range: {
                const uint32_t rhs = ast.nodes[n].data.rhs;
                if (rhs == ZIG_INDEX_NONE) return ast.nodes[n].main_token + end_offset;
                n = rhs;
                break;
            }

            case ZIG_NODE_field_access:
            case ZIG_NODE_unwrap_optional:
            case ZIG_NODE_asm_simple: return ast.nodes[n].data.rhs + end_offset;
            case ZIG_NODE_grouped_expression:
            case ZIG_NODE_asm_input: return ast.nodes[n].data.rhs + end_offset;
            case ZIG_NODE_multiline_string_literal:
            case ZIG_NODE_error_set_decl: return ast.nodes[n].data.rhs + end_offset;
            case ZIG_NODE_asm_output: return ast.nodes[n].data.rhs + end_offset;
            case ZIG_NODE_error_value: return ast.nodes[n].main_token + 2 + end_offset;

            case ZIG_NODE_anyframe_literal:
            case ZIG_NODE_char_literal:
            case ZIG_NODE_number_literal:
            case ZIG_NODE_unreachable_literal:
            case ZIG_NODE_identifier:
            case ZIG_NODE_deref:
            case ZIG_NODE_enum_literal:
            case ZIG_NODE_string_literal: return ast.nodes[n].main_token + end_offset;

            case ZIG_NODE_return_: {
                const uint32_t child = ast.nodes[n].data.lhs;
                if (child == ZIG_INDEX_NONE) return ast.nodes[n].main_token + end_offset;
                n = child;
                break;
            }

            case ZIG_NODE_call: {
                const ZigSubRange params = extra_range(ast, ast.nodes[n].data.rhs);
                assert(params.start != params.end);
                end_offset += 1;  // for the rparen
                n = ast.extra[params.end - 1];  // last parameter
                break;
            }
            case ZIG_NODE_tagged_union_enum_tag: {
                const uint32_t arg = ast.nodes[n].data.lhs, extra_index = ast.nodes[n].data.rhs;
                const ZigSubRange members = extra_range(ast, extra_index);
                if (members.start == members.end) {
                    end_offset += 4;  // for the rparen + rparen + lbrace + rbrace
                    n = arg;
                } else {
                    end_offset += 1;  // for the rbrace
                    n = ast.extra[members.end - 1];  // last parameter
                }
                break;
            }
            case ZIG_NODE_call_comma:
            case ZIG_NODE_tagged_union_enum_tag_trailing: {
                const ZigSubRange params = extra_range(ast, ast.nodes[n].data.rhs);
                assert(params.start != params.end);
                end_offset += 2;  // for the comma/semicolon + rparen/rbrace
                n = ast.extra[params.end - 1];  // last parameter
                break;
            }
            case ZIG_NODE_switch_: {
                const uint32_t condition = ast.nodes[n].data.lhs, extra_index = ast.nodes[n].data.rhs;
                const ZigSubRange cases = extra_range(ast, extra_index);
                if (cases.start == cases.end) {
                    end_offset += 3;  // rparen, lbrace, rbrace
                    n = condition;
                } else {
                    end_offset += 1;  // for the rbrace
                    n = ast.extra[cases.end - 1];  // last case
                }
                break;
            }
            case ZIG_NODE_container_decl_arg: {
                const uint32_t arg = ast.nodes[n].data.lhs, extra_index = ast.nodes[n].data.rhs;
                const ZigSubRange members = extra_range(ast, extra_index);
                if (members.end == members.start) {
                    end_offset += 3;  // for the rparen + lbrace + rbrace
                    n = arg;
                } else {
                    end_offset += 1;  // for the rbrace
                    n = ast.extra[members.end - 1];  // last parameter
                }
                break;
            }
            case ZIG_NODE_asm_: {
                return ast.extra[ast.nodes[n].data.rhs + 3] + end_offset;
            }
            case ZIG_NODE_array_init:
            case ZIG_NODE_struct_init: {
                const ZigSubRange elements = extra_range(ast, ast.nodes[n].data.rhs);
                assert(elements.start != elements.end);
                end_offset += 1;  // for the rbrace
                n = ast.extra[elements.end - 1];  // last element
                break;
            }
            case ZIG_NODE_array_init_comma:
            case ZIG_NODE_struct_init_comma:
            case ZIG_NODE_container_decl_arg_trailing:
            case ZIG_NODE_switch_comma: {
                const ZigSubRange members = extra_range(ast, ast.nodes[n].data.rhs);
                assert(members.start != members.end);
                end_offset += 2;  // for the comma + rbrace
                n = ast.extra[members.end - 1];  // last parameter
                break;
            }
            case ZIG_NODE_array_init_dot:
            case ZIG_NODE_struct_init_dot:
            case ZIG_NODE_block:
            case ZIG_NODE_container_decl:
            case ZIG_NODE_tagged_union:
            case ZIG_NODE_builtin_call: {
                const ZigSubRange range = node_range(ast, n);
                assert(range.start != range.end);
                end_offset += 1;  // for the rbrace
                n = ast.extra[range.end - 1];  // last statement
                break;
            }
            case ZIG_NODE_array_init_dot_comma:
            case ZIG_NODE_struct_init_dot_comma:
            case ZIG_NODE_block_semicolon:
            case ZIG_NODE_container_decl_trailing:
            case ZIG_NODE_tagged_union_trailing:
            case ZIG_NODE_builtin_call_comma: {
                const ZigSubRange range = node_range(ast, n);
                assert(range.start != range.end);
                end_offset += 2;  // for the comma/semicolon + rbrace/rparen
                n = ast.extra[range.end - 1];  // last member
                break;
            }
            case ZIG_NODE_call_one: {
                const uint32_t first_param = ast.nodes[n].data.rhs;
                end_offset += 1;  // for the rparen
                if (first_param == ZIG_INDEX_NONE) return ast.nodes[n].main_token + end_offset;
                n = first_param;
                break;
            }

            case ZIG_NODE_array_init_dot_two:
            case ZIG_NODE_block_two:
            case ZIG_NODE_builtin_call_two:
            case ZIG_NODE_struct_init_dot_two:
            case ZIG_NODE_container_decl_two:
            case ZIG_NODE_tagged_union_two: {
                const uint32_t opt_lhs = ast.nodes[n].data.lhs, opt_rhs = ast.nodes[n].data.rhs;
                if (opt_rhs != ZIG_INDEX_NONE) {
                    end_offset += 1;  // for the rparen/rbrace
                    n = opt_rhs;
                } else if (opt_lhs != ZIG_INDEX_NONE) {
                    end_offset += 1;  // for the rparen/rbrace
                    n = opt_lhs;
                } else {
                    switch (ast.nodes[n].tag) {
                        case ZIG_NODE_array_init_dot_two:
                        case ZIG_NODE_block_two:
                        case ZIG_NODE_struct_init_dot_two: end_offset += 1; break;  // rbrace
                        case ZIG_NODE_builtin_call_two: end_offset += 2; break;  // lparen/lbrace + rparen/rbrace
                        case ZIG_NODE_container_decl_two: {
                            uint32_t i = 2;  // lbrace + rbrace
                            while (token_tag(ast, ast.nodes[n].main_token + i) == ZIG_TOKEN_container_doc_comment) i += 1;
                            end_offset += i;
                            break;
                        }
                        case ZIG_NODE_tagged_union_two: {
                            uint32_t i = 5;  // (enum) {}
                            while (token_tag(ast, ast.nodes[n].main_token + i) == ZIG_TOKEN_container_doc_comment) i += 1;
                            end_offset += i;
                            break;
                        }
                        default: assert(false);
                    }
                    return ast.nodes[n].main_token + end_offset;
                }
                break;
            }
            case ZIG_NODE_array_init_dot_two_comma:
            case ZIG_NODE_builtin_call_two_comma:
            case ZIG_NODE_block_two_semicolon:
            case ZIG_NODE_struct_init_dot_two_comma:
            case ZIG_NODE_container_decl_two_trailing:
            case ZIG_NODE_tagged_union_two_trailing: {
                const uint32_t opt_lhs = ast.nodes[n].data.lhs, opt_rhs = ast.nodes[n].data.rhs;
                end_offset += 2;  // for the comma/semicolon + rbrace/rparen
                if (opt_rhs != ZIG_INDEX_NONE) {
                    n = opt_rhs;
                } else {
                    assert(opt_lhs != ZIG_INDEX_NONE);
                    n = opt_lhs;
                }
                break;
            }
            case ZIG_NODE_simple_var_decl: {
                const uint32_t type_node = ast.nodes[n].data.lhs, init_node = ast.nodes[n].data.rhs;
                if (init_node != ZIG_INDEX_NONE) {
                    n = init_node;
                } else if (type_node != ZIG_INDEX_NONE) {
                    n = type_node;
                } else {
                    end_offset += 1;  // from mut token to name
                    return ast.nodes[n].main_token + end_offset;
                }
                break;
            }
            case ZIG_NODE_aligned_var_decl: {
                const uint32_t align_node = ast.nodes[n].data.lhs, init_node = ast.nodes[n].data.rhs;
                if (init_node != ZIG_INDEX_NONE) {
                    n = init_node;
                } else {
                    end_offset += 1;  // for the rparen
                    n = align_node;
                }
                break;
            }
            case ZIG_NODE_global_var_decl: {
                const uint32_t extra_index = ast.nodes[n].data.lhs, init_node = ast.nodes[n].data.rhs;
                if (init_node != ZIG_INDEX_NONE) {
                    n = init_node;
                } else {
                    const uint32_t *global = ast.extra + extra_index;
                    if (global[3] != ZIG_INDEX_NONE) {
                        end_offset += 1;  // for the rparen
                        n = global[3];
                    } else if (global[2] != ZIG_INDEX_NONE) {
                        end_offset += 1;  // for the rparen
                        n = global[2];
                    } else if (global[1] != ZIG_INDEX_NONE) {
                        end_offset += 1;  // for the rparen
                        n = global[1];
                    } else if (global[0] != ZIG_INDEX_NONE) {
                        n = global[0];
                    } else {
                        end_offset += 1;  // from mut token to name
                        return ast.nodes[n].main_token + end_offset;
                    }
                }
                break;
            }
            case ZIG_NODE_local_var_decl: {
                const uint32_t extra_index = ast.nodes[n].data.lhs, init_node = ast.nodes[n].data.rhs;
                if (init_node != ZIG_INDEX_NONE) {
                    n = init_node;
                } else {
                    end_offset += 1;  // for the rparen
                    n = ast.extra[extra_index + 1];
                }
                break;
            }
            case ZIG_NODE_container_field_init: {
                const uint32_t type_expr = ast.nodes[n].data.lhs, value_expr = ast.nodes[n].data.rhs;
                n = value_expr == ZIG_INDEX_NONE ? type_expr : value_expr;
                break;
            }

            case ZIG_NODE_array_access:
            case ZIG_NODE_array_init_one:
            case ZIG_NODE_container_field_align:
                end_offset += 1;  // for the rbracket/rbrace/rparen
                n = ast.nodes[n].data.rhs;
                break;
            case ZIG_NODE_container_field: n = ast.extra[ast.nodes[n].data.rhs + 1]; break;

            case ZIG_NODE_struct_init_one: {
                const uint32_t first_field = ast.nodes[n].data.rhs;
                end_offset += 1;  // rbrace
                if (first_field == ZIG_INDEX_NONE) return ast.nodes[n].main_token + end_offset;
                n = first_field;
                break;
            }
            case ZIG_NODE_slice_open:
                end_offset += 2;  // ellipsis2 + rbracket, or comma + rparen
                n = ast.nodes[n].data.rhs;
                break;
            case ZIG_NODE_array_init_one_comma:
                end_offset += 2;  // comma + rbrace
                n = ast.nodes[n].data.rhs;
                break;
            case ZIG_NODE_call_one_comma:
            case ZIG_NODE_struct_init_one_comma:
                end_offset += 2;  // ellipsis2 + rbracket, or comma + rparen
                n = ast.nodes[n].data.rhs;
                break;
            case ZIG_NODE_slice:
                end_offset += 1;  // rbracket
                n = ast.extra[ast.nodes[n].data.rhs + 1];
                break;
            case ZIG_NODE_slice_sentinel:
                end_offset += 1;  // rbracket
                n = ast.extra[ast.nodes[n].data.rhs + 2];
                break;

            case ZIG_NODE_continue_:
            case ZIG_NODE_break_: {
                const uint32_t opt_label = ast.nodes[n].data.lhs, opt_rhs = ast.nodes[n].data.rhs;
                if (opt_rhs != ZIG_INDEX_NONE) {
                    n = opt_rhs;
                } else if (opt_label != ZIG_INDEX_NONE) {
                    return opt_label + end_offset;
                } else {
                    return ast.nodes[n].main_token + end_offset;
                }
                break;
            }
            case ZIG_NODE_while_cont: n = ast.extra[ast.nodes[n].data.rhs + 1]; break;
            case ZIG_NODE_while_: n = ast.extra[ast.nodes[n].data.rhs + 2]; break;
            case ZIG_NODE_if_: n = ast.extra[ast.nodes[n].data.rhs + 1]; break;
            case ZIG_NODE_for_: {
                const uint32_t extra_index = ast.nodes[n].data.lhs, f = ast.nodes[n].data.rhs;
                const uint32_t index = extra_index + (f & UINT32_C(0x7fffffff)) + (f >> 31);
                n = ast.extra[index];
                break;
            }
            case ZIG_NODE_array_type_sentinel:
                n = ast.extra[ast.nodes[n].data.rhs + 1];
                break;
            default: assert(false); return 0;
        }
    }
}

