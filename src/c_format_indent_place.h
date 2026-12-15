#ifndef MEP_C_FORMAT_INDENT_PLACE_H
#define MEP_C_FORMAT_INDENT_PLACE_H

#include "c_format_indent_scope.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct CFmtIndentPlacement {
    void *context;
    CFmtIndentDescribe describe;
    CFmtIndentFrame *(*frame)(void *context, size_t index);
    unsigned (*newline_column)(void *context);
    bool (*is_if)(const void *token);
    void (*whitespace)(void *context, unsigned newlines, unsigned spaces, unsigned column,
                       bool aligned, bool directive);
    const void *current, *first;
    size_t depth;
    unsigned *column, *start_level, *lowest_level;
    unsigned first_indent, continuation_width, column_limit, max_empty_lines;
    unsigned first_shift_penalty, indent_penalty;
    bool align_operands, break_before_ternary, dry_run, directive, macro_body, import, declaration;
    bool all_parameters_next_line, all_arguments_next_line;
} CFmtIndentPlacement;

void cfmt_indent_place_current(const CFmtIndentPlacement *place, unsigned extra_spaces);
unsigned cfmt_indent_place_newline(const CFmtIndentPlacement *place);

typedef enum CFmtAdvanceScope {
    CFMT_ADVANCE_OPEN_EXPRESSION,
    CFMT_ADVANCE_CLOSE_SCOPE,
    CFMT_ADVANCE_OPEN_SCOPE,
    CFMT_ADVANCE_CLOSE_EXPRESSION,
} CFmtAdvanceScope;

typedef struct CFmtIndentAdvance {
    void *context;
    CFmtIndentDescribe describe;
    CFmtIndentFrame *(*frame)(void *context, size_t index);
    CFmtIndentFrame *(*top)(void *context);
    void (*scope)(void *context, CFmtAdvanceScope scope);
    const void *current;
    size_t depth;
    unsigned *column, *lowest_level, *string_start;
    unsigned first_indent;
    bool newline, break_before_ternary;
} CFmtIndentAdvance;

typedef struct CFmtAdvanceResult {
    const void *previous_noncomment;
    bool allow_break;
} CFmtAdvanceResult;

CFmtAdvanceResult cfmt_indent_advance(const CFmtIndentAdvance *advance);

#ifdef __cplusplus
}
#endif

#endif
