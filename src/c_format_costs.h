#ifndef MEP_C_FORMAT_COSTS_H
#define MEP_C_FORMAT_COSTS_H

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct CFmtCostToken {
    void *previous;
    const void *next, *next_operator;
    StrView text;
    uint16_t kind;
    uint8_t type;
    unsigned nesting, parameters, operator_index, column_width, spaces;
    bool multi_variable, closes_template, can_break;
} CFmtCostToken;

typedef CFmtCostToken (*CFmtCostDescribe)(const void *token);

typedef struct CFmtSplitCosts {
    CFmtCostDescribe describe;
    const void *first;
    unsigned scope_resolution, return_type, member_access, open_paren;
    unsigned first_argument, template_declaration, assignment;
    bool might_be_function;
} CFmtSplitCosts;

unsigned cfmt_split_penalty(const CFmtSplitCosts *costs, const void *right, bool in_function);
void cfmt_unbreakable_tail_lengths(void *last, CFmtCostDescribe describe, void (*set_length)(void *, unsigned));

#ifdef __cplusplus
}
#endif

#endif
