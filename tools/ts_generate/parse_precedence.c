#include "parse_precedence.h"

static bool matches(TsPrecedenceMember member, TsParsePrecedence precedence) {
    if (!member.is_symbol) return precedence.kind == TS_PARSE_PREC_NAME && sv_eq(member.value, precedence.name);
    for (size_t i = 0; i < precedence.symbol_count; ++i)
        if (sv_eq(member.value, precedence.symbols[i])) return true;
    return false;
}

int ts_parse_precedence_compare(TsParsePrecedence left, TsParsePrecedence right,
                                const TsPrecedenceOrder *orders, size_t count) {
    if (left.kind != TS_PARSE_PREC_NAME && right.kind != TS_PARSE_PREC_NAME) {
        const int32_t a = left.kind == TS_PARSE_PREC_INT ? left.integer : 0;
        const int32_t b = right.kind == TS_PARSE_PREC_INT ? right.integer : 0;
        if (a || b) return (a > b) - (a < b);
    }
    for (size_t i = 0; i < count; ++i) {
        bool saw_left = false, saw_right = false;
        for (size_t j = 0; j < orders[i].count; ++j) {
            const TsPrecedenceMember member = orders[i].members[j];
            if (matches(member, left)) {
                saw_left = true;
                if (saw_right) return -1;
            } else if (matches(member, right)) {
                saw_right = true;
                if (saw_left) return 1;
            }
        }
    }
    return 0;
}

static bool is_repeat_conflict(const uint32_t *variables, size_t count) {
    if (!count) return false;
    for (size_t i = 1; i < count; ++i)
        if (variables[i] != variables[0]) return false;
    return true;
}

TsShiftDecision ts_shift_conflict_decide(const TsParsePrecedence *shifts, size_t shift_count, TsParsePrecedence reduction,
                                         const TsPrecedenceOrder *orders, size_t order_count, const uint32_t *variables,
                                         size_t variable_count, bool first_is_auxiliary, TsReductionAssociativity assoc) {
    if (first_is_auxiliary && is_repeat_conflict(variables, variable_count))
        return (TsShiftDecision){TS_SHIFT_REPEAT, false};

    bool less = false, more = false;
    for (size_t i = 0; i < shift_count; ++i) {
        const int order = ts_parse_precedence_compare(shifts[i], reduction, orders, order_count);
        less |= order < 0;
        more |= order > 0;
        if (less && more) return (TsShiftDecision){TS_SHIFT_UNRESOLVED, false};
    }
    if (more) return (TsShiftDecision){TS_SHIFT_KEEP, false};
    if (less) return (TsShiftDecision){TS_SHIFT_REDUCE, false};
    if (!assoc.unassociated && assoc.left != assoc.right)
        return (TsShiftDecision){assoc.left ? TS_SHIFT_REDUCE : TS_SHIFT_KEEP, true};
    return (TsShiftDecision){TS_SHIFT_UNRESOLVED, true};
}
