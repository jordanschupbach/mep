#include "minimize_parse.h"
#include "unit_reductions.h"

#include "base/map.h"
#include "base/mem.h"
#include "base/sort.h"

static int compare_terminal(const void *left, const void *right, void *context) {
    (void)context;
    const TsRuleSymbol a = ((const TsParseTerminalView *)left)->symbol;
    const TsRuleSymbol b = ((const TsParseTerminalView *)right)->symbol;
    if (a.kind != b.kind) return (a.kind > b.kind) - (a.kind < b.kind);
    return (a.index > b.index) - (a.index < b.index);
}

static int compare_goto(const void *left, const void *right, void *context) {
    (void)context;
    const size_t a = ((const TsParseGotoView *)left)->symbol;
    const size_t b = ((const TsParseGotoView *)right)->symbol;
    return (a > b) - (a < b);
}

static void fill_terminal_views(const TsParseRow *row, TsParseTerminalView *terminals) {
    for (size_t i = 0; i < row->terminals.len; ++i) {
        const TsParseTerminalRow *entry = &row->terminals.items[i];
        terminals[i] = (TsParseTerminalView){entry->symbol, entry->actions.items, entry->actions.len};
    }
}

static TsParseStateView row_view(const TsParseRow *row, Arena *arena) {
    TsParseTerminalView *terminals = arena_alloc(arena, xmul(row->terminals.len, sizeof(*terminals)));
    TsParseGotoView *gotos = arena_alloc(arena, xmul(row->gotos.len, sizeof(*gotos)));
    fill_terminal_views(row, terminals);
    for (size_t i = 0; i < row->gotos.len; ++i) gotos[i] = row->gotos.items[i];
    sort_stable(terminals, row->terminals.len, sizeof(*terminals), compare_terminal, NULL);
    sort_stable(gotos, row->gotos.len, sizeof(*gotos), compare_goto, NULL);
    return (TsParseStateView){terminals, row->terminals.len, gotos, row->gotos.len, &row->reserved};
}

static void remap_row(TsParseRow *row, const size_t *ids) {
    for (size_t i = 0; i < row->terminals.len; ++i) {
        TsParseTerminalRow *entry = &row->terminals.items[i];
        for (size_t j = 0; j < entry->actions.len; ++j) {
            TsParseActionView *action = &entry->actions.items[j];
            if (action->kind == TS_PARSE_SHIFT) action->state = ids[action->state];
        }
    }
    for (size_t i = 0; i < row->gotos.len; ++i) {
        TsParseGotoView *go = &row->gotos.items[i];
        if (!go->shift_extra) go->state = ids[go->state];
    }
}

static uint64_t terminal_key(TsRuleSymbol symbol) {
    return (uint64_t)symbol.index * 8 + symbol.kind;
}

static void clear_reserved_tokens(TsParseRow *row) {
    for (size_t i = 0; i < row->terminals.len; ++i) {
        const TsRuleSymbol symbol = row->terminals.items[i].symbol;
        switch (symbol.kind) {
        case TS_RULE_TERMINAL: ts_tokens_remove(&row->reserved, TS_TOKEN_TERMINAL, symbol.index); break;
        case TS_RULE_EXTERNAL: ts_tokens_remove(&row->reserved, TS_TOKEN_EXTERNAL, symbol.index); break;
        case TS_RULE_END: ts_tokens_remove(&row->reserved, TS_TOKEN_END, 0); break;
        case TS_RULE_END_OF_EXTRA: ts_tokens_remove(&row->reserved, TS_TOKEN_END_OF_EXTRA, 0); break;
        case TS_RULE_NONTERMINAL: break;
        }
    }
}

static TsParseRow merge_group(TsParseRows *rows, const TsParseStateIds *group) {
    TsParseRow *first = &rows->items[group->items[0]];
    TsParseRow result = *first;
    *first = (TsParseRow){0};
    if (group->len == 1) return result;

    IntMap terminals, gotos;
    intmap_init(&terminals, sizeof(size_t));
    intmap_init(&gotos, sizeof(size_t));
    for (size_t i = 0; i < result.terminals.len; ++i)
        *(size_t *)intmap_put(&terminals, terminal_key(result.terminals.items[i].symbol), NULL) = i;
    for (size_t i = 0; i < result.gotos.len; ++i)
        *(size_t *)intmap_put(&gotos, result.gotos.items[i].symbol, NULL) = i;

    for (size_t k = 1; k < group->len; ++k) {
        TsParseRow *other = &rows->items[group->items[k]];
        for (size_t i = 0; i < other->terminals.len; ++i) {
            TsParseTerminalRow *entry = &other->terminals.items[i];
            bool added;
            size_t *index = intmap_put(&terminals, terminal_key(entry->symbol), &added);
            if (added) {
                *index = result.terminals.len;
                array_push(&result.terminals, *entry);
            } else {
                array_free(&result.terminals.items[*index].actions);
                result.terminals.items[*index] = *entry;
            }
            *entry = (TsParseTerminalRow){0};
        }
        for (size_t i = 0; i < other->gotos.len; ++i) {
            const TsParseGotoView entry = other->gotos.items[i];
            bool added;
            size_t *index = intmap_put(&gotos, entry.symbol, &added);
            if (added) {
                *index = result.gotos.len;
                array_push(&result.gotos, entry);
            } else {
                result.gotos.items[*index] = entry;
            }
        }
        ts_tokens_union(&result.reserved, &other->reserved);
        clear_reserved_tokens(&result);
        ts_parse_row_free(other);
    }

    intmap_free(&gotos);
    intmap_free(&terminals);
    return result;
}

static void merge_rows(TsParseRows *rows, const TsParseMinimizeInput *input) {
    Arena scratch;
    arena_init(&scratch);
    size_t *cores = arena_alloc(&scratch, xmul(rows->len, sizeof(*cores)));
    size_t *ids = arena_alloc(&scratch, xmul(rows->len, sizeof(*ids)));
    TsParseStateView *views = arena_alloc(&scratch, xmul(rows->len, sizeof(*views)));
    for (size_t i = 0; i < rows->len; ++i) {
        cores[i] = rows->items[i].core_id;
        views[i] = row_view(&rows->items[i], &scratch);
    }
    TsParseCompat compat = {views, input->keywords, input->external_partners,
                            input->conflicts, input->token_count, input->word};
    TsParseStateGroups groups = {0};
    ts_parse_state_groups(cores, rows->len, &compat, ts_parse_states_conflict, ts_parse_successors_differ, &groups, ids);

    TsParseRows merged = {0};
    array_reserve(&merged, groups.len);
    for (size_t i = 0; i < groups.len; ++i) {
        TsParseRow row = merge_group(rows, &groups.items[i]);
        remap_row(&row, ids);
        array_push(&merged, row);
    }
    ts_parse_rows_free(rows);
    *rows = merged;
    ts_parse_state_groups_free(&groups);
    arena_free(&scratch);
}

static void remove_units(TsParseRows *rows, const TsParseMinimizeInput *input) {
    size_t *units = xmalloc(xmul(rows->len, sizeof(*units)));
    ARRAY(TsParseTerminalView) terminals = {0};
    for (size_t i = 0; i < rows->len; ++i) {
        const TsParseRow *row = &rows->items[i];
        array_reserve(&terminals, row->terminals.len);
        fill_terminal_views(row, terminals.items);
        const TsParseStateView view = {.terminals = terminals.items, .terminal_count = row->terminals.len};
        units[i] = ts_parse_unit_symbol(&view, input->unit_eligible, input->nonterminal_count);
    }
    array_free(&terminals);

    ARRAY(TsParseGotoView) gotos = {0};
    for (size_t i = 0; i < rows->len; ++i) {
        TsParseRow *row = &rows->items[i];
        // Keep the original gotos available while updating this row's destinations.
        array_reserve(&gotos, row->gotos.len);
        for (size_t j = 0; j < row->gotos.len; ++j) gotos.items[j] = row->gotos.items[j];
        sort_stable(gotos.items, row->gotos.len, sizeof(*gotos.items), compare_goto, NULL);
        const TsParseStateView view = {.gotos = gotos.items, .goto_count = row->gotos.len};
        for (size_t j = 0; j < row->terminals.len; ++j) {
            TsParseTerminalRow *entry = &row->terminals.items[j];
            for (size_t k = 0; k < entry->actions.len; ++k) {
                TsParseActionView *action = &entry->actions.items[k];
                if (action->kind == TS_PARSE_SHIFT)
                    action->state = ts_parse_follow_units(&view, units, rows->len, action->state);
            }
        }
        for (size_t j = 0; j < row->gotos.len; ++j) {
            TsParseGotoView *go = &row->gotos.items[j];
            if (!go->shift_extra) go->state = ts_parse_follow_units(&view, units, rows->len, go->state);
        }
    }
    array_free(&gotos);
    free(units);
}

static void order_rows(TsParseRows *rows) {
    Arena scratch;
    arena_init(&scratch);
    const size_t count = rows->len;
    size_t *sizes = arena_alloc(&scratch, xmul(count, sizeof(*sizes)));
    size_t *order = arena_alloc(&scratch, xmul(count, sizeof(*order)));
    size_t *ids = arena_alloc(&scratch, xmul(count, sizeof(*ids)));
    uint8_t *referenced = arena_calloc(&scratch, count, sizeof(*referenced));
    for (size_t i = 0; i < count; ++i) {
        const TsParseRow *row = &rows->items[i];
        sizes[i] = row->terminals.len + row->gotos.len;
        for (size_t j = 0; j < row->terminals.len; ++j) {
            const TsParseTerminalRow *entry = &row->terminals.items[j];
            for (size_t k = 0; k < entry->actions.len; ++k) {
                const TsParseActionView action = entry->actions.items[k];
                if (action.kind == TS_PARSE_SHIFT) referenced[action.state] = true;
            }
        }
        for (size_t j = 0; j < row->gotos.len; ++j) {
            const TsParseGotoView go = row->gotos.items[j];
            if (!go.shift_extra) referenced[go.state] = true;
        }
    }

    const size_t kept = ts_order_parse_states(sizes, referenced, count, order, ids);
    TsParseRows ordered = {0};
    array_reserve(&ordered, kept);
    for (size_t i = 0; i < kept; ++i) {
        TsParseRow *row = &rows->items[order[i]];
        remap_row(row, ids);
        array_push(&ordered, *row);
        *row = (TsParseRow){0};
    }
    ts_parse_rows_free(rows);
    *rows = ordered;
    arena_free(&scratch);
}

void ts_minimize_parse(TsParseRows *rows, const TsParseMinimizeInput *input) {
    if (!rows->len) return;
    merge_rows(rows, input);
    remove_units(rows, input);
    order_rows(rows);
}
