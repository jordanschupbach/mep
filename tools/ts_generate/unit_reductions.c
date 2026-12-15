#include "unit_reductions.h"

size_t ts_parse_unit_symbol(const TsParseStateView *state, const uint8_t *eligible, size_t symbol_count) {
    size_t symbol = SIZE_MAX;
    for (size_t i = 0; i < state->terminal_count; ++i) {
        const TsParseTerminalView *terminal = &state->terminals[i];
        for (size_t j = 0; j < terminal->count; ++j) {
            const TsParseActionView *action = &terminal->actions[j];
            if (action->kind == TS_PARSE_SHIFT_EXTRA) continue;
            if (action->kind != TS_PARSE_REDUCE || action->child_count != 1 || action->production_id != 0 ||
                action->symbol.kind != TS_RULE_NONTERMINAL || action->symbol.index >= symbol_count ||
                !eligible[action->symbol.index] || (symbol != SIZE_MAX && symbol != action->symbol.index))
                return SIZE_MAX;
            symbol = action->symbol.index;
        }
    }
    return symbol;
}

static const TsParseGotoView *find_goto(const TsParseStateView *source, size_t symbol) {
    size_t left = 0, right = source->goto_count;
    while (left < right) {
        const size_t mid = left + (right - left) / 2;
        if (source->gotos[mid].symbol < symbol) left = mid + 1;
        else right = mid;
    }
    if (left == source->goto_count || source->gotos[left].symbol != symbol) return NULL;
    return &source->gotos[left];
}

size_t ts_parse_follow_units(const TsParseStateView *source, const size_t *units, size_t count, size_t target) {
    size_t current = target;
    for (size_t visited = 0; visited < count; ++visited) {
        const size_t symbol = units[current];
        if (symbol == SIZE_MAX) return current;
        const TsParseGotoView *next = find_goto(source, symbol);
        if (!next || next->shift_extra) return target;
        current = next->state;
    }
    return target;
}
