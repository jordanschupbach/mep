#pragma once
#include "crystal_format_check.h"
#include "crystal_format_api.h"
#include "crystal_format_layout.h"
#include "crystal_format_text.h"
#include <string.h>

typedef struct {
    CrystalFormatState state;
    CrLexer lexer_;
    CrAst synth_;
    CrToken *tok_;
    CrMacro macro_state_;
    StrView error;
} CrFormatter;
typedef struct {
    bool a, b;
    int c;
} CrArgs;
typedef struct {
    CrNode *first;
    int second;
} CrChunk;
typedef StrView CrOptString;
enum { CR_NO_COLUMN = -1000000000 };
extern const CrystalStatementSpaceOps statement_space_ops_;
extern const CrystalWhitespaceOps whitespace_ops_;
extern const CrystalTypeTokenOps type_token_ops_;
static inline bool AsciiWhitespace(uint32_t c) { return c == ' ' || (c >= '\t' && c <= '\r'); }
static inline uint64_t Id(const CrNode *node) { return (uint64_t)(uintptr_t)node; }
static inline CrNode *Last(CrNodes nodes) { return nodes.len ? nodes.items[nodes.len - 1] : NULL; }
static inline StrView integer(Arena *a, long long n) {
    Str s = str_printf("%lld", n);
    return cr_take(a, &s);
}
static inline void cf_error(CrFormatter *self, StrView error) {
    if (!self->error.len && !self->lexer_.error.message.len)
        self->error = error;
}
static inline CrNode *cf_make(CrFormatter *self, CrystalNodeKind kind) { return cr_make(&self->synth_, kind); }
static inline CrNode *cf_nop(CrFormatter *self) { return cf_make(self, CRYSTAL_NODE_Nop); }
static inline void cf_declare_var(CrFormatter *self, StrView name) { crystal_format_scope_add(&self->state, name); }
static inline void cf_add_align(CrystalFormatAlignArray *a, CrystalFormatAlignInfo info) {
    crystal_format_add_align(a, &info);
}
static inline void cf_slash_is_regex(CrFormatter *self) { self->lexer_.slash_is_regex = true; }
static inline void cf_slash_is_not_regex(CrFormatter *self) { self->lexer_.slash_is_regex = false; }
static inline bool cf_inside_macro_p(CrFormatter *self) { return self->state.inside_macro_ != 0; }
StrView cf_finish(CrFormatter *self);
CrNode *cf_string_literal(CrFormatter *self, StrView value);
CrNode *cf_new_call(CrFormatter *self, CrNode *obj, StrView name, CrNodes args);
CrNode *cf_expressions_from(CrFormatter *self, CrNodes exps);
CrToken *cf_next_token(CrFormatter *self);
CrToken *cf_next_string_token(CrFormatter *self);
CrToken *cf_next_string_array_token(CrFormatter *self);
void cf_next_macro_token(CrFormatter *self);
bool cf_skip_space(CrFormatter *self, bool write_comma, bool consume_newline);
bool cf_skip_space_at(CrFormatter *self, int indent, bool write_comma);
bool cf_skip_space_or_newline(CrFormatter *self, bool last, bool at_least_one, bool next_comes_end);
bool cf_skip_space_or_newline_at(CrFormatter *self, int indent, bool last, bool at_least_one, bool next_comes_end);
bool cf_skip_space_write_line(CrFormatter *self);
void cf_skip_semicolon(CrFormatter *self);
bool cf_skip_semicolon_or_space(CrFormatter *self);
void cf_skip_semicolon_or_space_or_newline(CrFormatter *self);
void cf_jump_semicolon(CrFormatter *self);
void cf_write_comment(CrFormatter *self, bool needs_indent, bool consume_newline, bool next_comes_end);
void cf_consume_newlines(CrFormatter *self, bool next_comes_end);
void cf_indent_node(CrFormatter *self, CrNode *node);
void cf_indent_node_at(CrFormatter *self, int indent, CrNode *node);
void cf_no_indent(CrFormatter *self, CrNode *node);
void cf_write_indent(CrFormatter *self, int indent);
void cf_write_indent_at(CrFormatter *self, int indent, CrNode *node);
void cf_write(CrFormatter *self, StrView s);
void cf_write_line(CrFormatter *self);
void cf_increment_line(CrFormatter *self);
void cf_decrement_line(CrFormatter *self);
void cf_increment_lines(CrFormatter *self, int count);
void cf_write_keyword(CrFormatter *self, CrystalKeyword keyword);
void cf_write_keyword_before(CrFormatter *self, const char *before, CrystalKeyword keyword);
void cf_write_keyword_after(CrFormatter *self, CrystalKeyword keyword, const char *after, bool skip_space_or_newline);
void cf_write_keyword_both(CrFormatter *self, const char *before, CrystalKeyword keyword, const char *after);
void cf_write_token(CrFormatter *self, CrystalTokenKind type);
void cf_write_token_before(CrFormatter *self, const char *before, CrystalTokenKind type);
void cf_write_token_after(CrFormatter *self, CrystalTokenKind type, const char *after);
void cf_write_token_both(CrFormatter *self, const char *before, CrystalTokenKind type, const char *after);
void cf_unexpected(CrFormatter *self, StrView expecting);
void cf_check_keyword(CrFormatter *self, CrystalKeyword k);
void cf_check_keyword_either(CrFormatter *self, CrystalKeyword a, CrystalKeyword b);
void cf_check(CrFormatter *self, CrystalTokenKind type);
void cf_check_either(CrFormatter *self, CrystalTokenKind a, CrystalTokenKind b);
void cf_check_end(CrFormatter *self);
bool cf_check_macro_whitespace(CrFormatter *self);
void cf_accept(CrFormatter *self, CrNode *node);
bool cf_visit(CrFormatter *self, CrNode *node);
bool cf_visit_builtin_call(CrFormatter *self, CrNode *node);
bool cf_visit_simple_node(CrFormatter *self, CrNode *node);
bool cf_visit_expressions(CrFormatter *self, CrNode *node);
bool cf_assign_p(CrFormatter *self, CrNode *exp);
int cf_assign_length(CrFormatter *self, CrNode *exp);
CrChunk cf_find_assign_chunk(CrFormatter *self, CrNodes expressions, size_t i);
bool cf_needs_two_lines_p(CrFormatter *self, CrNode *node, CrNode *next_node);
bool cf_visit_string_literal(CrFormatter *self, CrNode *node);
void cf_write_sanitized_string_body(CrFormatter *self, bool escape);
bool cf_visit_string_interpolation(CrFormatter *self, CrNode *node, CrToken *token, int line, int column,
                                   int old_indent, int old_string_continuation, bool wrote_token);
void cf_consume_heredocs(CrFormatter *self);
bool cf_visit_regex_literal(CrFormatter *self, CrNode *node);
void cf_format_regex_modifiers(CrFormatter *self);
bool cf_space_then(CrFormatter *self, uint32_t expected);
bool cf_space_slash_newline_p(CrFormatter *self);
bool cf_space_newline_p(CrFormatter *self);
bool cf_visit_array_literal(CrFormatter *self, CrNode *node);
bool cf_visit_hash_literal(CrFormatter *self, CrNode *node);
void cf_format_hash_entry(CrFormatter *self, CrNode *hash, CrEntry entry);
bool cf_visit_named_tuple_literal(CrFormatter *self, CrNode *node);
void cf_format_named_tuple_entry(CrFormatter *self, CrNode *hash, CrNamedEntry entry);
void cf_format_collection_entry(CrFormatter *self, CrNode *hash, CrNode *key, const StrView *name, CrNode *value);
void cf_format_named_argument_name(CrFormatter *self, StrView name);
void cf_finish_list(CrFormatter *self, CrystalTokenKind suffix, bool has_newlines, bool found_comment,
                    bool found_first_newline, bool write_space_at_end);
bool cf_check_hash_info(CrFormatter *self, CrNode *hash, const CrNode *key, int start_line, int start_column,
                        int middle_column);
bool cf_visit_joined_expression(CrFormatter *self, CrNode *node, CrNode *left, CrNode *right, CrNode *tail);
bool cf_check_open_paren(CrFormatter *self);
void cf_check_close_paren(CrFormatter *self);
bool cf_visit_path(CrFormatter *self, CrNode *node);
bool cf_visit_generic(CrFormatter *self, CrNode *node);
bool cf_visit_generic_inner(CrFormatter *self, CrNode *node);
bool cf_visit_union(CrFormatter *self, CrNode *node);
bool cf_visit_if_or_unless(CrFormatter *self, CrNode *node, CrystalKeyword keyword);
void cf_format_if_at_cond(CrFormatter *self, CrNode *node, CrystalKeyword keyword, bool check_end);
void cf_format_elsif(CrFormatter *self, CrNode *node_else, CrystalKeyword keyword);
bool cf_format_while_or_until(CrFormatter *self, CrNode *node, CrystalKeyword keyword);
void cf_format_nested(CrFormatter *self, CrNode *node, int indent, bool write_end_line, bool write_indent);
bool cf_format_nested_with_end(CrFormatter *self, CrNode *node, int column, bool write_end_line);
void cf_format_end(CrFormatter *self, int column);
bool cf_visit_def(CrFormatter *self, CrNode *node);
int cf_format_def_args(CrFormatter *self, CrNode *node);
int cf_format_def_args_at(CrFormatter *self, CrNodes args, CrNode *block_arg, int splat_index, bool variadic,
                          CrNode *double_splat, bool yields);
void cf_format_parameter_annotations(CrFormatter *self, CrNode *node);
bool cf_at_skip_p(CrFormatter *self);
bool cf_visit_fun_def(CrFormatter *self, CrNode *node);
bool cf_visit_macro(CrFormatter *self, CrNode *node);
void cf_format_macro_literal_only(CrFormatter *self, CrNode *node, StrView source, int macro_node_line);
bool cf_format_macro_body(CrFormatter *self, CrNode *node);
bool cf_format_macro_end(CrFormatter *self);
bool cf_visit_macro_literal(CrFormatter *self, CrNode *node);
bool cf_visit_macro_verbatim(CrFormatter *self, CrNode *node);
bool cf_visit_macro_expression(CrFormatter *self, CrNode *node);
bool cf_visit_macro_if(CrFormatter *self, CrNode *node);
bool cf_format_macro_if_epilogue(CrFormatter *self, CrNode *node, CrMacro macro_state, bool check_end);
bool cf_visit_macro_for(CrFormatter *self, CrNode *node);
bool cf_visit_macro_var(CrFormatter *self, CrNode *node);
void cf_write_macro_slashes(CrFormatter *self);
void cf_format_macro_contents(CrFormatter *self, CrNode *node, int macro_node_line);
CrOptString cf_macro_literal_contents(CrFormatter *self, CrNode *node);
bool cf_only_macro_literal_p(CrFormatter *self, CrNode *node);
void cf_extract_macro_literal_contents(CrFormatter *self, CrNode *node, StrView *io);
StrView cf_subformat(CrFormatter *self, StrView source, int preserve_offset);
bool cf_visit_arg(CrFormatter *self, CrNode *node);
void cf_reset_macro_state(CrFormatter *self);
bool cf_visit_splat(CrFormatter *self, CrNode *node, CrystalTokenKind token);
bool cf_visit_proc_notation(CrFormatter *self, CrNode *node);
bool cf_visit_call(CrFormatter *self, CrNode *node);
bool cf_format_setter(CrFormatter *self, CrNode *node, int indent, CrystalTokenKind index);
CrArgs cf_format_call_args(CrFormatter *self, CrNode *node, bool has_parentheses, int base_indent);
CrArgs cf_format_args(CrFormatter *self, CrNodes args, bool has_parentheses, const CrNodes *named_args,
                      CrNode *block_arg, int needed_indent, bool do_consume_newlines);
CrArgs cf_format_args_simple(CrFormatter *self, CrNodes args, int needed_indent, bool do_consume_newlines);
CrArgs cf_format_named_args(CrFormatter *self, CrNodes args, CrNodes named_args, int needed_indent);
bool cf_format_argument_separator(CrFormatter *self, bool named, bool positional, int indent);
bool cf_format_block_arg(CrFormatter *self, CrNode *block_arg, int needed_indent);
void cf_finish_args(CrFormatter *self, bool has_parentheses, bool has_newlines, bool ends_with_newline,
                    bool found_comment, int column);
void cf_format_parenthesized_args(CrFormatter *self, CrNodes args, const CrNodes *named_args);
bool cf_visit_named_argument(CrFormatter *self, CrNode *node);
void cf_format_block(CrFormatter *self, CrNode *node, bool needs_space);
void cf_clear_object(CrFormatter *self, CrNode *node);
CrNode *cf_format_block_args(CrFormatter *self, CrNodes args, CrNode *node);
CrNode *cf_remove_to_skip(CrFormatter *self, CrNode *node, int to_skip);
bool cf_format_binary(CrFormatter *self, CrNode *node, CrystalTokenKind token, CrystalTokenKind alternative);
bool cf_visit_not(CrFormatter *self, CrNode *node);
bool cf_visit_assign(CrFormatter *self, CrNode *node);
bool cf_visit_op_assign(CrFormatter *self, CrNode *node);
void cf_accept_assign_value_after_equals(CrFormatter *self, CrNode *value, bool check_align);
void cf_accept_assign_value(CrFormatter *self, CrNode *value, bool check_align);
void cf_format_assignment_value(CrFormatter *self, CrNode *value, bool after_equals, bool check_align);
bool cf_check_assign_length(CrFormatter *self, CrNode *exp);
void cf_check_assign_align(CrFormatter *self, int before_column, CrNode *exp);
bool cf_visit_visibility_modifier(CrFormatter *self, CrNode *node);
bool cf_visit_module_def(CrFormatter *self, CrNode *node);
bool cf_visit_annotation_def(CrFormatter *self, CrNode *node);
bool cf_visit_class_def(CrFormatter *self, CrNode *node);
void cf_format_type_vars(CrFormatter *self, CrNode *node);
bool cf_visit_c_struct_or_union_def(CrFormatter *self, CrNode *node);
bool cf_visit_lib_def(CrFormatter *self, CrNode *node);
bool cf_visit_enum_def(CrFormatter *self, CrNode *node);
bool cf_format_declaration(CrFormatter *self, CrNode *node, CrystalKeyword keyword, CrNode *base, int *depth);
bool cf_visit_type_declaration(CrFormatter *self, CrNode *node);
bool cf_visit_uninitialized_var(CrFormatter *self, CrNode *node);
bool cf_format_control_expression(CrFormatter *self, CrNode *node, CrystalKeyword keyword);
int cf_opening_curly_brace_count(CrFormatter *self);
bool cf_visit_yield(CrFormatter *self, CrNode *node);
bool cf_visit_case(CrFormatter *self, CrNode *node);
bool cf_format_when(CrFormatter *self, CrNode *case_node, CrNode *node, bool align_number);
bool cf_visit_select(CrFormatter *self, CrNode *node);
bool cf_visit_annotation(CrFormatter *self, CrNode *node);
bool cf_visit_multi_assign(CrFormatter *self, CrNode *node);
void cf_format_multi_assign_values(CrFormatter *self, CrNodes values);
bool cf_visit_exception_handler(CrFormatter *self, CrNode *node);
bool cf_format_type_binding(CrFormatter *self, CrNode *node, CrystalKeyword keyword, CrNode *value);
void cf_format_proc_args(CrFormatter *self, CrNodes args, bool literal);
bool cf_visit_proc_pointer(CrFormatter *self, CrNode *node);
bool cf_visit_proc_literal(CrFormatter *self, CrNode *node);
bool cf_visit_external_var(CrFormatter *self, CrNode *node);
bool cf_visit_metaclass(CrFormatter *self, CrNode *node);
bool cf_visit_asm(CrFormatter *self, CrNode *node);
bool cf_visit_asm_operand(CrFormatter *self, CrNode *node);
static inline void cf_write_indent_here(CrFormatter *self) { cf_write_indent(self, self->state.indent_); }
static inline void cf_write_kw(CrFormatter *self, CrystalKeyword k) {
    cf_write(self, sv_from_cstr(crystal_keyword_name(k)));
}
static inline void cf_write_tok(CrFormatter *self, CrystalTokenKind t) {
    cf_write(self, sv_from_cstr(crystal_token_name(t)));
}
static inline void cf_next_token_skip_space(CrFormatter *self) {
    cf_next_token(self);
    cf_skip_space(self, false, true);
}
static inline void cf_next_token_skip_space_or_newline(CrFormatter *self) {
    cf_next_token(self);
    cf_skip_space_or_newline(self, false, false, false);
}
static inline bool cf_next_token_skip_space_b(CrFormatter *self) {
    cf_next_token(self);
    return cf_skip_space(self, false, true);
}
static inline void cf_format_nested_here(CrFormatter *self, CrNode *node) {
    cf_format_nested(self, node, self->state.indent_, true, true);
}
static inline bool cf_format_nested_with_end_here(CrFormatter *self, CrNode *node) {
    return cf_format_nested_with_end(self, node, self->state.indent_, true);
}
static inline CrArgs cf_format_args_here(CrFormatter *self, CrNodes args, bool paren) {
    return cf_format_args(self, args, paren, NULL, NULL, self->state.indent_ + 2, false);
}
static inline CrNodes cf_nodes(Arena *a, CrNode **items, size_t count) {
    CrNodes list = {0};
    for (size_t i = 0; i < count; i++)
        arena_push(a, &list, items[i]);
    return list;
}
static inline size_t cr_length(StrView v) { return crystal_utf8_length(v.ptr, v.len); }
void cf_init(CrFormatter *self, StrView src);
void cf_free(CrFormatter *self);
