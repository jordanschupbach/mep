#ifndef MEP_C_FORMAT_INDENT_STATE_H
#define MEP_C_FORMAT_INDENT_STATE_H

#include "c_format_indent_scope.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef ARRAY(CFmtIndentFrame) CFmtIndentStack;

typedef struct CFmtIndentState {
    unsigned Column, StartOfLineLevel, LowestLevelOnLine, StartOfStringLiteral, FirstIndent;
    bool NoContinuation, NoLineBreak, IgnoreStackForComparison;
} CFmtIndentState;

void cfmt_indent_stack_copy(CFmtIndentStack *destination, const CFmtIndentStack *source);
void cfmt_indent_stack_free(CFmtIndentStack *stack);
void cfmt_indent_stack_push(CFmtIndentStack *stack, CFmtIndentFrame frame);
void cfmt_indent_stack_close_expressions(CFmtIndentStack *stack, unsigned count);
void cfmt_indent_stack_break_parameters(CFmtIndentStack *stack);
void cfmt_indent_initialize(CFmtIndentState *state, CFmtIndentStack *stack, unsigned indent,
                            unsigned starting_column, unsigned newlines_before);
bool cfmt_indent_state_less(const CFmtIndentState *left, const CFmtIndentState *right,
                            const CFmtIndentStack *left_stack, const CFmtIndentStack *right_stack);
unsigned cfmt_indent_implicit_column(StrView source, unsigned column, size_t start, size_t end, bool multiline);
unsigned cfmt_indent_directive_limit(unsigned limit, bool directive);

#ifdef __cplusplus
}
#endif

#endif
