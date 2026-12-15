/*
 * Ported from Zig (https://ziglang.org), lib/std/zig/, under the MIT license:
 *
 * The MIT License (Expat)
 *
 * Copyright (c) Zig contributors
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
 * THE SOFTWARE.
 */
#ifndef MEP_ZIG_AST_CORE_H
#define MEP_ZIG_AST_CORE_H

#include "base/str.h"

#define ZIG_TOKEN_TAGS(X)                                                                                         \
    X(invalid) X(invalid_periodasterisks) X(identifier) X(string_literal) X(multiline_string_literal_line)       \
    X(char_literal) X(eof) X(builtin) X(bang) X(pipe) X(pipe_pipe) X(pipe_equal) X(equal) X(equal_equal)         \
    X(equal_angle_bracket_right) X(bang_equal) X(l_paren) X(r_paren) X(semicolon) X(percent) X(percent_equal)    \
    X(l_brace) X(r_brace) X(l_bracket) X(r_bracket) X(period) X(period_asterisk) X(ellipsis2) X(ellipsis3)       \
    X(caret) X(caret_equal) X(plus) X(plus_plus) X(plus_equal) X(plus_percent) X(plus_percent_equal)             \
    X(plus_pipe) X(plus_pipe_equal) X(minus) X(minus_equal) X(minus_percent) X(minus_percent_equal)              \
    X(minus_pipe) X(minus_pipe_equal) X(asterisk) X(asterisk_equal) X(asterisk_asterisk) X(asterisk_percent)     \
    X(asterisk_percent_equal) X(asterisk_pipe) X(asterisk_pipe_equal) X(arrow) X(colon) X(slash)                 \
    X(slash_equal) X(comma) X(ampersand) X(ampersand_equal) X(question_mark) X(angle_bracket_left)               \
    X(angle_bracket_left_equal) X(angle_bracket_angle_bracket_left) X(angle_bracket_angle_bracket_left_equal)    \
    X(angle_bracket_angle_bracket_left_pipe) X(angle_bracket_angle_bracket_left_pipe_equal)                      \
    X(angle_bracket_right) X(angle_bracket_right_equal) X(angle_bracket_angle_bracket_right)                     \
    X(angle_bracket_angle_bracket_right_equal) X(tilde) X(number_literal) X(doc_comment)                         \
    X(container_doc_comment) X(keyword_addrspace) X(keyword_align) X(keyword_allowzero) X(keyword_and)           \
    X(keyword_anyframe) X(keyword_anytype) X(keyword_asm) X(keyword_break) X(keyword_callconv)                   \
    X(keyword_catch) X(keyword_comptime) X(keyword_const) X(keyword_continue) X(keyword_defer)                   \
    X(keyword_else) X(keyword_enum) X(keyword_errdefer) X(keyword_error) X(keyword_export) X(keyword_extern)     \
    X(keyword_fn) X(keyword_for) X(keyword_if) X(keyword_inline) X(keyword_noalias) X(keyword_noinline)          \
    X(keyword_nosuspend) X(keyword_opaque) X(keyword_or) X(keyword_orelse) X(keyword_packed) X(keyword_pub)      \
    X(keyword_resume) X(keyword_return) X(keyword_linksection) X(keyword_struct) X(keyword_suspend)              \
    X(keyword_switch) X(keyword_test) X(keyword_threadlocal) X(keyword_try) X(keyword_union)                     \
    X(keyword_unreachable) X(keyword_var) X(keyword_volatile) X(keyword_while)

#define ZIG_NODE_TAGS(X)                                                                                          \
    X(root, "root") X(test_decl, "test_decl") X(global_var_decl, "global_var_decl")                                \
    X(local_var_decl, "local_var_decl") X(simple_var_decl, "simple_var_decl")                                      \
    X(aligned_var_decl, "aligned_var_decl") X(errdefer_, "errdefer") X(defer_, "defer") X(catch_, "catch")         \
    X(field_access, "field_access") X(unwrap_optional, "unwrap_optional") X(equal_equal, "equal_equal")            \
    X(bang_equal, "bang_equal") X(less_than, "less_than") X(greater_than, "greater_than")                          \
    X(less_or_equal, "less_or_equal") X(greater_or_equal, "greater_or_equal") X(assign_mul, "assign_mul")          \
    X(assign_div, "assign_div") X(assign_mod, "assign_mod") X(assign_add, "assign_add")                            \
    X(assign_sub, "assign_sub") X(assign_shl, "assign_shl") X(assign_shl_sat, "assign_shl_sat")                    \
    X(assign_shr, "assign_shr") X(assign_bit_and, "assign_bit_and") X(assign_bit_xor, "assign_bit_xor")            \
    X(assign_bit_or, "assign_bit_or") X(assign_mul_wrap, "assign_mul_wrap") X(assign_add_wrap, "assign_add_wrap")  \
    X(assign_sub_wrap, "assign_sub_wrap") X(assign_mul_sat, "assign_mul_sat") X(assign_add_sat, "assign_add_sat")  \
    X(assign_sub_sat, "assign_sub_sat") X(assign, "assign") X(assign_destructure, "assign_destructure")            \
    X(merge_error_sets, "merge_error_sets") X(mul, "mul") X(div, "div") X(mod, "mod")                              \
    X(array_mult, "array_mult") X(mul_wrap, "mul_wrap") X(mul_sat, "mul_sat") X(add, "add") X(sub, "sub")          \
    X(array_cat, "array_cat") X(add_wrap, "add_wrap") X(sub_wrap, "sub_wrap") X(add_sat, "add_sat")                \
    X(sub_sat, "sub_sat") X(shl, "shl") X(shl_sat, "shl_sat") X(shr, "shr") X(bit_and, "bit_and")                  \
    X(bit_xor, "bit_xor") X(bit_or, "bit_or") X(orelse_, "orelse") X(bool_and, "bool_and")                         \
    X(bool_or, "bool_or") X(bool_not, "bool_not") X(negation, "negation") X(bit_not, "bit_not")                    \
    X(negation_wrap, "negation_wrap") X(address_of, "address_of") X(try_, "try")                                   \
    X(optional_type, "optional_type") X(array_type, "array_type") X(array_type_sentinel, "array_type_sentinel")    \
    X(ptr_type_aligned, "ptr_type_aligned") X(ptr_type_sentinel, "ptr_type_sentinel") X(ptr_type, "ptr_type")      \
    X(ptr_type_bit_range, "ptr_type_bit_range") X(slice_open, "slice_open") X(slice, "slice")                      \
    X(slice_sentinel, "slice_sentinel") X(deref, "deref") X(array_access, "array_access")                          \
    X(array_init_one, "array_init_one") X(array_init_one_comma, "array_init_one_comma")                            \
    X(array_init_dot_two, "array_init_dot_two") X(array_init_dot_two_comma, "array_init_dot_two_comma")            \
    X(array_init_dot, "array_init_dot") X(array_init_dot_comma, "array_init_dot_comma")                            \
    X(array_init, "array_init") X(array_init_comma, "array_init_comma") X(struct_init_one, "struct_init_one")      \
    X(struct_init_one_comma, "struct_init_one_comma") X(struct_init_dot_two, "struct_init_dot_two")                \
    X(struct_init_dot_two_comma, "struct_init_dot_two_comma") X(struct_init_dot, "struct_init_dot")                \
    X(struct_init_dot_comma, "struct_init_dot_comma") X(struct_init, "struct_init")                                \
    X(struct_init_comma, "struct_init_comma") X(call_one, "call_one") X(call_one_comma, "call_one_comma")          \
    X(call, "call") X(call_comma, "call_comma") X(switch_, "switch") X(switch_comma, "switch_comma")               \
    X(switch_case_one, "switch_case_one") X(switch_case_inline_one, "switch_case_inline_one")                      \
    X(switch_case, "switch_case") X(switch_case_inline, "switch_case_inline") X(switch_range, "switch_range")       \
    X(while_simple, "while_simple") X(while_cont, "while_cont") X(while_, "while") X(for_simple, "for_simple")     \
    X(for_, "for") X(for_range, "for_range") X(if_simple, "if_simple") X(if_, "if") X(suspend_, "suspend")         \
    X(resume_, "resume") X(continue_, "continue") X(break_, "break") X(return_, "return")                          \
    X(fn_proto_simple, "fn_proto_simple") X(fn_proto_multi, "fn_proto_multi") X(fn_proto_one, "fn_proto_one")      \
    X(fn_proto, "fn_proto") X(fn_decl, "fn_decl") X(anyframe_type, "anyframe_type")                                \
    X(anyframe_literal, "anyframe_literal") X(char_literal, "char_literal") X(number_literal, "number_literal")     \
    X(unreachable_literal, "unreachable_literal") X(identifier, "identifier") X(enum_literal, "enum_literal")       \
    X(string_literal, "string_literal") X(multiline_string_literal, "multiline_string_literal")                    \
    X(grouped_expression, "grouped_expression") X(builtin_call_two, "builtin_call_two")                            \
    X(builtin_call_two_comma, "builtin_call_two_comma") X(builtin_call, "builtin_call")                            \
    X(builtin_call_comma, "builtin_call_comma") X(error_set_decl, "error_set_decl")                                \
    X(container_decl, "container_decl") X(container_decl_trailing, "container_decl_trailing")                      \
    X(container_decl_two, "container_decl_two") X(container_decl_two_trailing, "container_decl_two_trailing")      \
    X(container_decl_arg, "container_decl_arg") X(container_decl_arg_trailing, "container_decl_arg_trailing")      \
    X(tagged_union, "tagged_union") X(tagged_union_trailing, "tagged_union_trailing")                              \
    X(tagged_union_two, "tagged_union_two") X(tagged_union_two_trailing, "tagged_union_two_trailing")              \
    X(tagged_union_enum_tag, "tagged_union_enum_tag")                                                              \
    X(tagged_union_enum_tag_trailing, "tagged_union_enum_tag_trailing")                                            \
    X(container_field_init, "container_field_init") X(container_field_align, "container_field_align")              \
    X(container_field, "container_field") X(comptime_, "comptime") X(nosuspend_, "nosuspend")                      \
    X(block_two, "block_two") X(block_two_semicolon, "block_two_semicolon") X(block, "block")                      \
    X(block_semicolon, "block_semicolon") X(asm_simple, "asm_simple") X(asm_, "asm") X(asm_output, "asm_output")   \
    X(asm_input, "asm_input") X(error_value, "error_value") X(error_union, "error_union")

#define ZIG_ERROR_TAGS(X)                                                                                         \
    X(asterisk_after_ptr_deref) X(chained_comparison_operators) X(decl_between_fields) X(expected_block)         \
    X(expected_block_or_assignment) X(expected_block_or_expr) X(expected_block_or_field)                         \
    X(expected_container_members) X(expected_expr) X(expected_expr_or_assignment) X(expected_expr_or_var_decl)   \
    X(expected_fn) X(expected_inlinable) X(expected_labelable) X(expected_param_list) X(expected_prefix_expr)    \
    X(expected_primary_type_expr) X(expected_pub_item) X(expected_return_type) X(expected_semi_or_else)         \
    X(expected_semi_or_lbrace) X(expected_statement) X(expected_suffix_op) X(expected_type_expr)                \
    X(expected_var_decl) X(expected_var_decl_or_fn) X(expected_loop_payload) X(expected_container)              \
    X(extern_fn_body) X(extra_addrspace_qualifier) X(extra_align_qualifier) X(extra_allowzero_qualifier)        \
    X(extra_const_qualifier) X(extra_volatile_qualifier) X(ptr_mod_on_array_child_type) X(invalid_bit_range)    \
    X(same_line_doc_comment) X(unattached_doc_comment) X(test_doc_comment) X(comptime_doc_comment)              \
    X(varargs_nonfinal) X(expected_semi_after_decl) X(expected_semi_after_stmt) X(expected_comma_after_field)   \
    X(expected_comma_after_arg) X(expected_comma_after_param) X(expected_comma_after_initializer)               \
    X(expected_comma_after_switch_prong) X(expected_comma_after_for_operand) X(expected_comma_after_capture)    \
    X(expected_initializer) X(mismatched_binary_op_whitespace) X(invalid_ampersand_ampersand)                   \
    X(c_style_container) X(expected_var_const) X(wrong_equal_var_decl) X(var_const_decl) X(extra_for_capture)  \
    X(for_input_not_captured) X(zig_style_container) X(previous_field) X(next_field) X(expected_token)          \
    X(invalid_byte) X(nesting_too_deep)

#ifdef __cplusplus
extern "C" {
#endif

#define ZIG_INDEX_NONE UINT32_MAX
#define ZIG_MAX_NESTING 1000u

typedef uint32_t ZigByteOffset;
typedef uint32_t ZigTokenIndex;
typedef uint32_t ZigNodeIndex;
typedef uint32_t ZigExtraIndex;

/* Tags are stored in one byte in the compact syntax tree. */
typedef uint8_t ZigTokenTag;
enum {
#define ZIG_X(name) ZIG_TOKEN_##name,
    ZIG_TOKEN_TAGS(ZIG_X)
#undef ZIG_X
    ZIG_TOKEN_TAG_COUNT
};
typedef uint8_t ZigNodeTag;
enum {
#define ZIG_X(name, spelling) ZIG_NODE_##name,
    ZIG_NODE_TAGS(ZIG_X)
#undef ZIG_X
    ZIG_NODE_TAG_COUNT
};
typedef uint8_t ZigErrorTag;
enum {
#define ZIG_X(name) ZIG_ERROR_##name,
    ZIG_ERROR_TAGS(ZIG_X)
#undef ZIG_X
    ZIG_ERROR_TAG_COUNT
};

typedef struct ZigSubRange {
    ZigExtraIndex start, end;
} ZigSubRange;

typedef struct ZigAstLocation {
    size_t line, column, line_start, line_end;
} ZigAstLocation;

typedef struct ZigAstSpan {
    ZigByteOffset start, end, main;
} ZigAstSpan;

typedef struct ZigNodeSlice {
    const ZigNodeIndex *items;
    size_t len;
} ZigNodeSlice;

StrView zig_node_tag_name(ZigNodeTag tag);
ZigAstLocation zig_ast_token_location(StrView source, ZigByteOffset start_offset, ZigByteOffset token_start);
ZigNodeSlice zig_ast_extra_slice(const uint32_t *extra, ZigExtraIndex start, uint32_t len);

#ifdef __cplusplus
}
#endif
#endif
