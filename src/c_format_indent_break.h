#ifndef MEP_C_FORMAT_INDENT_BREAK_H
#define MEP_C_FORMAT_INDENT_BREAK_H

#include "c_format_annotation_pass.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct CFmtIndentBreakToken {
    const void *previous, *next, *matching, *next_operator;
    StrView text;
    uint16_t kind;
    uint8_t type;
    CFmtBraceKind brace;
    unsigned level, parameters, total, newlines;
    unsigned width, selector_width, fake_closers, block_parameters;
    unsigned spaces, operator_index, split_penalty;
    uint16_t parent_bracket;
    bool multi_variable, starts_expression, unescaped_newline;
    bool has_children;
    bool opens_conditional;
    bool can_break, must_break, closes_block, ends_expression, closes_template, after_directive, multiline;
} CFmtIndentBreakToken;

CFmtIndentBreakToken cfmt_describe_indent_break_token(const void *token);

typedef struct CFmtIndentBreak {
    const void *context;
    const void *current, *first;
    CFmtIndentBreakToken (*describe)(const void *token);
    unsigned (*matching_length)(const void *context);
    unsigned (*newline_column)(const void *context);
    bool (*closes_scope_after_block)(const void *token);
    unsigned column, start_level, lowest_level, limit, directive_limit, last_total;
    unsigned call_continuation, first_lessless;
    CFmtLineType line_type;
    bool closing_brace_break, unwrapped_builder, multiple_inlined_blocks;
    bool no_line_break, no_operand_break, break_parameter, chained_conditional, selector_found;
    bool break_before_ternary, wrapped_return_type, no_continuation;
} CFmtIndentBreak;

bool cfmt_indent_can_break(const CFmtIndentBreak *rules);
bool cfmt_indent_must_break(const CFmtIndentBreak *rules);

typedef CFmtIndentBreakToken (*CFmtIndentDescribe)(const void *token);

typedef struct CFmtIndentScope {
    const void *opener;
    bool break_before_close;
} CFmtIndentScope;

unsigned cfmt_indent_matching_length(CFmtIndentDescribe describe, const void *opener,
                                    const void *stack, size_t count,
                                    CFmtIndentScope (*scope)(const void *stack, size_t index));

typedef struct CFmtNewlineColumn {
    CFmtIndentDescribe describe;
    const void *current, *first;
    size_t depth;
    unsigned first_indent, continuation_width, string_start;
    unsigned indent, last_space, parent_block_indent, parent_last_space;
    unsigned first_lessless, call_continuation, question_column, variable_pos, colon_pos, subscript_start;
    bool align_operands, wrapped_conditional, selector_found, align_colons, pragma;
} CFmtNewlineColumn;

unsigned cfmt_indent_newline_column(const CFmtNewlineColumn *layout);

#ifdef __cplusplus
}
#endif

#endif
