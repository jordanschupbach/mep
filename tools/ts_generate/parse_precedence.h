#ifndef MEP_TS_GENERATE_PARSE_PRECEDENCE_H
#define MEP_TS_GENERATE_PARSE_PRECEDENCE_H

#include "rule_view.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum TsParsePrecKind { TS_PARSE_PREC_NONE, TS_PARSE_PREC_INT, TS_PARSE_PREC_NAME } TsParsePrecKind;

typedef struct TsParsePrecedence {
    TsParsePrecKind kind;
    int32_t integer;
    StrView name;
    const StrView *symbols;
    size_t symbol_count;
} TsParsePrecedence;

typedef struct TsPrecedenceMember {
    StrView value;
    bool is_symbol;
} TsPrecedenceMember;

typedef struct TsPrecedenceOrder {
    const TsPrecedenceMember *members;
    size_t count;
} TsPrecedenceOrder;

int ts_parse_precedence_compare(TsParsePrecedence left, TsParsePrecedence right,
                                const TsPrecedenceOrder *orders, size_t count);

typedef enum TsShiftChoice {
    TS_SHIFT_UNRESOLVED, TS_SHIFT_REPEAT, TS_SHIFT_KEEP, TS_SHIFT_REDUCE,
} TsShiftChoice;

typedef struct TsReductionAssociativity {
    bool left, right, unassociated;
} TsReductionAssociativity;

typedef struct TsShiftDecision {
    TsShiftChoice choice;
    bool considered_associativity;
} TsShiftDecision;

// Each shift precedence has at most one symbol name. The variables list
// contains the conflicting item variables in item order.
TsShiftDecision ts_shift_conflict_decide(const TsParsePrecedence *shifts, size_t shift_count, TsParsePrecedence reduction,
                                         const TsPrecedenceOrder *orders, size_t order_count, const uint32_t *variables,
                                         size_t variable_count, bool first_is_auxiliary, TsReductionAssociativity assoc);

#ifdef __cplusplus
}
#endif

#endif
