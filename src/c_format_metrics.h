#ifndef MEP_C_FORMAT_METRICS_H
#define MEP_C_FORMAT_METRICS_H

#include "c_format_break_rules.h"
#include "c_format_costs.h"
#include "c_format_spacing.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct CFmtMetricToken {
    void *previous, *next, *matching;
    const void *first_child_start, *last_child_end;
    size_t children;
    uint16_t kind;
    uint8_t type;
    CFmtBraceKind brace;
    unsigned width, total, spaces, binding_strength;
    bool multiline, finalized, unescaped_newline, must_break;
} CFmtMetricToken;

typedef struct CFmtTokenMetrics {
    unsigned spaces, total, penalty;
    bool must_break, can_break;
} CFmtTokenMetrics;

typedef struct CFmtLineMetrics {
    CFmtMetricToken (*describe)(const void *);
    void (*set_line_start)(void *, unsigned total, bool force_break);
    void (*force_break)(void *);
    void (*set_metrics)(void *, CFmtTokenMetrics);
    void (*set_tail)(void *, unsigned);
    void (*prepare_role)(void *, unsigned column_limit);
    void (*set_indent)(void *, unsigned);
    CFmtSpaceRules space;
    CFmtBreakRules breaks;
    CFmtSplitCosts costs;
    void *first, *last;
    unsigned column_limit, first_start_column, trailing_comment_spaces, indent;
} CFmtLineMetrics;

void cfmt_measure_first_token(const CFmtLineMetrics *line);
void cfmt_measure_line(const CFmtLineMetrics *line);

#ifdef __cplusplus
}
#endif

#endif
