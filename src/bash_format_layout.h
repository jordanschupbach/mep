#ifndef MEP_BASH_FORMAT_LAYOUT_H
#define MEP_BASH_FORMAT_LAYOUT_H

#include "bash_format_text.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum BashFormatLoop {
    BASH_FORMAT_CONDITION_LOOP, BASH_FORMAT_ARITHMETIC_LOOP, BASH_FORMAT_WORD_LOOP,
} BashFormatLoop;

typedef struct BashFormatBodyInfo {
    size_t statements;
    bool present;
} BashFormatBodyInfo;

typedef struct BashFormatCompoundOps {
    BashFormatBodyInfo (*body_info)(void *context, size_t body);
    bool (*one_line)(void *context, size_t open, size_t close);
    bool (*at_line_start)(void *context);
    void (*keyword)(void *context, size_t keyword);
    void (*condition)(void *context, size_t body, size_t keyword, size_t next);
    void (*body)(void *context, size_t body, size_t next, bool inline_body);
    bool (*try_body)(void *context, size_t body, size_t next);
    bool (*try_if)(void *context);
    void (*after)(void *context, size_t keyword);
    void (*arithmetic_header)(void *context);
    void (*word_header)(void *context);
} BashFormatCompoundOps;

typedef enum BashFormatElementKind {
    BASH_FORMAT_ASSIGNMENT, BASH_FORMAT_WORD, BASH_FORMAT_REDIRECT,
} BashFormatElementKind;

typedef struct BashFormatElementView {
    BashRange range;
    int rendered_end_line;
    bool declaration, heredoc;
} BashFormatElementView;

typedef struct BashFormatSimpleOps {
    BashFormatElementView (*view)(const void *context, BashFormatElementKind kind, size_t index);
    void (*element)(void *context, BashFormatElementKind kind, size_t index);
    void (*newline)(void *context);
} BashFormatSimpleOps;

void bash_format_simple(BashFormatOutput *output, const BashFormatSimpleOps *ops, void *context,
                        size_t assignments, size_t words, size_t redirects);

typedef struct BashFormatPoint { int line, col; } BashFormatPoint;
typedef struct BashFormatChainOps {
    BashRange (*range)(const void *context, size_t index);
    StrView (*separator)(const void *context, size_t index);
    void (*child)(void *context, size_t index);
    void (*comments)(void *context, BashFormatPoint point);
    void (*newline)(void *context);
} BashFormatChainOps;

void bash_format_chain(BashFormatOutput *output, bool *in_rhs, size_t count,
                       const BashFormatChainOps *ops, void *context);

typedef struct BashFormatStatementOps {
    BashRange (*range)(const void *context, size_t index);
    bool (*background)(const void *context, size_t index);
    void (*statement)(void *context, size_t index);
    void (*comments)(void *context, BashFormatPoint point);
    void (*start_line)(void *context, BashFormatPoint point);
} BashFormatStatementOps;

void bash_format_statements(BashFormatOutput *output, bool *in_rhs, size_t count, BashFormatPoint end,
    bool inline_items, bool final_separator, const BashFormatStatementOps *ops, void *context);

typedef struct BashFormatConditionTerm {
    BashRange range;
    bool logical, open, close;
} BashFormatConditionTerm;

typedef struct BashFormatConditionOps {
    BashFormatConditionTerm (*term)(const void *context, size_t index);
    void (*emit_term)(void *context, size_t index);
    void (*keyword)(void *context, bool closing);
    void (*comments)(void *context, BashFormatPoint point);
    void (*newline)(void *context);
} BashFormatConditionOps;

void bash_format_condition(BashFormatOutput *output, size_t count, BashFormatPoint close,
                           const BashFormatConditionOps *ops, void *context);
void bash_format_function_header(BashFormatOutput *output, StrView name, StrView before_body, bool keyword);
typedef struct BashFormatRedirectOps {
    int (*line)(const void *context, size_t index);
    void (*redirect)(void *context, size_t index);
    void (*newline)(void *context);
} BashFormatRedirectOps;

void bash_format_compound_redirects(BashFormatOutput *output, size_t count, const int *last_token_line,
                                    const BashFormatRedirectOps *ops, void *context);

typedef struct BashFormatCaseItemView {
    BashRange range, body_range, first_statement;
    StrView terminator;
    size_t patterns, statements;
    bool has_body, keyword_pattern;
} BashFormatCaseItemView;

typedef struct BashFormatCaseOps {
    bool (*one_line)(void *context);
    bool (*try_inline)(void *context);
    BashFormatPoint (*closing_point)(void *context);
    void (*header)(void *context);
    void (*closer)(void *context, bool inline_case);
    BashFormatCaseItemView (*item)(void *context, size_t index);
    BashRange (*pattern_range)(void *context, size_t item, size_t pattern);
    void (*pattern)(void *context, size_t item, size_t pattern);
    void (*body)(void *context, size_t item, BashFormatPoint end, bool inline_body);
    bool (*has_comment)(void *context, BashFormatPoint start, BashFormatPoint end);
    void (*case_comments)(void *context, BashFormatPoint point);
    void (*start_line)(void *context, BashFormatPoint point);
    void (*newline)(void *context);
    void (*token_end)(void *context, BashFormatPoint point);
} BashFormatCaseOps;

void bash_format_case(BashFormatOutput *output, const BashFormatCaseOps *ops, void *context,
                      size_t items, bool indent_patterns);
void bash_format_case_inline(BashFormatOutput *output, const BashFormatCaseOps *ops, void *context, size_t items);

void bash_format_if(const BashFormatCompoundOps *ops, void *context, size_t keywords, size_t bodies, bool has_else);
void bash_format_if_body(const BashFormatCompoundOps *ops, void *context, size_t bodies, bool has_else, bool in_line);
void bash_format_loop(const BashFormatCompoundOps *ops, void *context, BashFormatLoop kind, bool has_in);
Str bash_format_arithmetic_loop_header(const StrView *parts, size_t count);
bool bash_format_inline_condition(size_t count, BashRange (*range)(const void *context, size_t index),
                                  const void *context, int keyword_end);

#ifdef __cplusplus
}
#endif
#endif
