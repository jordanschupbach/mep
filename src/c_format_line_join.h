#ifndef MEP_C_FORMAT_LINE_JOIN_H
#define MEP_C_FORMAT_LINE_JOIN_H

#include "c_format_annotation_pass.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct CFmtJoinToken {
    void *next, *previous;
    uint16_t kind;
    uint8_t type;
    CFmtBraceKind brace;
    StrView text;
    unsigned total, spaces;
    bool must_break, unescaped_newline, first;
    unsigned original_column, original_newlines;
    int cached_newlines;
    uint8_t directive;
} CFmtJoinToken;

typedef struct CFmtJoinLine {
    void *first, *last;
    CFmtLineType type;
    unsigned level;
    bool directive, macro_body, continuation;
} CFmtJoinLine;

typedef struct CFmtJoinRules {
    const void *lines;
    size_t count;
    CFmtJoinLine (*line)(const void *, size_t);
    CFmtJoinToken (*token)(const void *);
    void (*empty_block)(void *, unsigned spaces);
    void (*link)(void *left, void *right);
    void (*set_total)(void *token, unsigned total);
    void (*set_last)(const void *lines, size_t index, void *token);
    unsigned column_limit;
    bool short_functions, empty_functions, short_blocks, nonempty_blocks;
    bool short_if, short_loops, short_cases, short_enums;
    bool split_empty_record, split_empty_function, wrap_function;
} CFmtJoinRules;

bool cfmt_line_starts_extern_block(const CFmtJoinRules *rules, CFmtJoinLine current);
unsigned cfmt_line_join_count(const CFmtJoinRules *rules, size_t index, unsigned indent);

void cfmt_line_join_apply(const CFmtJoinRules *rules, size_t index, unsigned count);

#ifdef __cplusplus
}
#endif

#endif
