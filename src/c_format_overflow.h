#ifndef MEP_C_FORMAT_OVERFLOW_H
#define MEP_C_FORMAT_OVERFLOW_H

#include "c_format_indent_break.h"
#include "c_format_line_comment.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct CFmtOverflow {
    void *context;
    CFmtIndentDescribe describe;
    CFmtCommentToken (*describe_comment)(const void *token);
    bool (*can_break_next)(void *context);
    void (*edit)(void *context, CFmtTokenWhitespaceEdit edit);
    const void *token;
    unsigned column, original_column, tab_width, column_limit, directive_limit, tail_length;
    unsigned string_penalty, comment_penalty, excess_penalty;
    bool dry_run, strict, break_strings, allow_break, unterminated, reflow, directive, directive_line, crlf;
} CFmtOverflow;

typedef struct CFmtOverflowResult {
    CFmtWrapResult wrap;
    const void *next;
    unsigned start_column;
    bool applied, consumed_section, break_before_parameter, no_continuation;
} CFmtOverflowResult;

bool cfmt_switches_formatting(StrView text);
CFmtOverflowResult cfmt_wrap_overflow(const CFmtOverflow *overflow);

typedef struct CFmtOverflowTrial {
    void *context;
    CFmtWrapResult (*simulate)(void *context, bool strict);
    void (*accept_strict)(void *context);
    void (*replay)(void *context, bool strict);
    bool dry_run;
} CFmtOverflowTrial;

unsigned cfmt_choose_overflow(const CFmtOverflowTrial *trial);
unsigned cfmt_excess_penalty(unsigned column, unsigned limit, unsigned penalty_per_column);

#ifdef __cplusplus
}
#endif

#endif
