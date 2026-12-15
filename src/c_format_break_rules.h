#ifndef MEP_C_FORMAT_BREAK_RULES_H
#define MEP_C_FORMAT_BREAK_RULES_H

#include "c_format_blocks.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct CFmtBreakToken {
    const void *previous, *next, *matching;
    uint16_t kind;
    uint8_t type;
    CFmtBraceKind brace;
    unsigned newlines;
    bool unescaped_newline, unterminated_literal, closes_template, attribute;
} CFmtBreakToken;

typedef struct CFmtBreakRules {
    CFmtBreakToken (*describe)(const void *token);
    const void *first;
    bool preserve_empty_lines, break_adjacent_strings, wrap_enum, wrap_struct, no_short_blocks;
    bool multi_variable_decl, align_pointers_right, break_before_ternary;
} CFmtBreakRules;

bool cfmt_must_break_before(const CFmtBreakRules *rules, const void *right);
bool cfmt_can_break_before(const CFmtBreakRules *rules, const void *right);

#ifdef __cplusplus
}
#endif

#endif
