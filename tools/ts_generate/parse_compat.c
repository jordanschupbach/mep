#include "parse_compat.h"

static int compare_symbol(TsRuleSymbol a, TsRuleSymbol b) {
    if (a.kind != b.kind) return (a.kind > b.kind) - (a.kind < b.kind);
    return (a.index > b.index) - (a.index < b.index);
}

static bool contains(const TsTokenSet *set, TsRuleSymbol token) {
    switch (token.kind) {
    case TS_RULE_TERMINAL: return ts_tokens_contains(set, TS_TOKEN_TERMINAL, token.index);
    case TS_RULE_EXTERNAL: return ts_tokens_contains(set, TS_TOKEN_EXTERNAL, token.index);
    case TS_RULE_END: return set->eof;
    case TS_RULE_END_OF_EXTRA: return set->end_of_extra;
    case TS_RULE_NONTERMINAL: return false;
    }
    return false;
}

static bool is_word(const TsParseCompat *context, TsRuleSymbol symbol) {
    return context->word && compare_symbol(*context->word, symbol) == 0;
}

static bool token_conflicts(const TsParseCompat *context, const TsParseStateView *state, TsRuleSymbol added) {
    if (added.kind == TS_RULE_END_OF_EXTRA || added.kind == TS_RULE_EXTERNAL) return true;
    if (contains(state->reserved, added)) return false;
    if (contains(context->external_partners, added)) return true;
    for (size_t i = 0; i < state->terminal_count; ++i) {
        const TsRuleSymbol present = state->terminals[i].symbol;
        if (present.kind != TS_RULE_TERMINAL) continue;
        if (is_word(context, present) && contains(context->keywords, added)) continue;
        if (is_word(context, added) && contains(context->keywords, present)) continue;
        if (ts_conflict_exists(context->conflicts[added.index * context->token_count + present.index]))
            return true;
    }
    return false;
}

static bool actions_conflict(const TsParseTerminalView *left, const TsParseTerminalView *right, const size_t *groups) {
    if (left->count != right->count) return true;
    for (size_t i = 0; i < left->count; ++i) {
        const TsParseActionView *a = &left->actions[i], *b = &right->actions[i];
        if (a->kind != b->kind) return true;
        if (a->kind == TS_PARSE_SHIFT) {
            if (groups[a->state] != groups[b->state] || a->is_repetition != b->is_repetition) return true;
        } else if (a->kind == TS_PARSE_REDUCE) {
            if (compare_symbol(a->symbol, b->symbol) || a->child_count != b->child_count ||
                a->dynamic_precedence != b->dynamic_precedence || a->production_id != b->production_id)
                return true;
        }
    }
    return false;
}

bool ts_parse_states_conflict(void *data, size_t left_id, size_t right_id, const size_t *groups) {
    const TsParseCompat *context = data;
    const TsParseStateView *left = &context->states[left_id], *right = &context->states[right_id];
    size_t i = 0, j = 0;
    while (i < left->terminal_count || j < right->terminal_count) {
        const TsParseTerminalView *a = i < left->terminal_count ? &left->terminals[i] : NULL;
        const TsParseTerminalView *b = j < right->terminal_count ? &right->terminals[j] : NULL;
        const int order = !a ? 1 : !b ? -1 : compare_symbol(a->symbol, b->symbol);
        if (order < 0) {
            if (token_conflicts(context, right, a->symbol)) return true;
            ++i;
        } else if (order > 0) {
            if (token_conflicts(context, left, b->symbol)) return true;
            ++j;
        } else {
            if (actions_conflict(a, b, groups)) return true;
            ++i;
            ++j;
        }
    }
    return false;
}

static bool shifts_differ(const TsParseStateView *left, const TsParseStateView *right, const size_t *groups) {
    size_t i = 0, j = 0;
    while (i < left->terminal_count && j < right->terminal_count) {
        const TsParseTerminalView *a = &left->terminals[i], *b = &right->terminals[j];
        const int order = compare_symbol(a->symbol, b->symbol);
        if (!order && a->count && b->count) {
            const TsParseActionView *la = &a->actions[a->count - 1], *ra = &b->actions[b->count - 1];
            if (la->kind == TS_PARSE_SHIFT && ra->kind == TS_PARSE_SHIFT && groups[la->state] != groups[ra->state])
                return true;
        }
        i += order <= 0;
        j += order >= 0;
    }
    return false;
}

static bool gotos_differ(const TsParseStateView *left, const TsParseStateView *right, const size_t *groups) {
    size_t i = 0, j = 0;
    while (i < left->goto_count && j < right->goto_count) {
        const TsParseGotoView *a = &left->gotos[i], *b = &right->gotos[j];
        if (a->symbol == b->symbol) {
            if (a->shift_extra != b->shift_extra || (!a->shift_extra && groups[a->state] != groups[b->state]))
                return true;
        }
        i += a->symbol <= b->symbol;
        j += a->symbol >= b->symbol;
    }
    return false;
}

bool ts_parse_successors_differ(void *data, size_t left_id, size_t right_id, const size_t *groups) {
    const TsParseCompat *context = data;
    const TsParseStateView *left = &context->states[left_id], *right = &context->states[right_id];
    return shifts_differ(left, right, groups) || gotos_differ(left, right, groups);
}
