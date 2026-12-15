#include "build_parse_table.h"
#include "follow_closure.h"
#include "parse_precedence.h"

#include "base/mem.h"
#include "base/sort.h"

#include <stdio.h>
#include <string.h>

_Static_assert((int)TS_FLAT_PREC_NONE == TS_PARSE_PREC_NONE &&
               (int)TS_FLAT_PREC_INT == TS_PARSE_PREC_INT &&
               (int)TS_FLAT_PREC_NAME == TS_PARSE_PREC_NAME, "precedence kinds must match");

typedef TsExtractSymbols Symbols;
typedef ARRAY(const TsLrItem *) Items;
typedef ARRAY(StrView) Names;

typedef struct Auxiliary {
    TsRuleSymbol symbol;
    const TsRuleSymbol *parents;
    size_t parent_count;
} Auxiliary;
typedef ARRAY(Auxiliary) Auxiliaries;

typedef struct State {
    TsLrItemSet items;
    Symbols preceding;
    Auxiliaries auxiliaries;
} State;

typedef struct Reduction {
    TsFlatPrecedence precedence;
    Symbols symbols;
    TsReductionAssociativity associativity;
} Reduction;

typedef struct ExtraStart {
    TsRuleSymbol token;
    size_t state;
} ExtraStart;

typedef struct ExpectedConflict {
    const Symbols *symbols;
    bool used;
} ExpectedConflict;

typedef struct Builder {
    const TsParseTableInput *input;
    TsParseRows *rows;
    TsProductionInfos *productions;
    TsParseStateIndex index;
    Arena memory;
    TsInheritedFields *inherited;
    TsPrecedenceOrder *orders;
    size_t order_count;
    ARRAY(State) states;
    ARRAY(ExtraStart) extras;
    ExpectedConflict *conflicts;
    size_t conflict_count;
    Str *error;
} Builder;

static uint64_t symbol_key(TsRuleSymbol symbol) {
    return ((uint64_t)symbol.kind << 56) | symbol.index;
}

static TsRuleSymbol symbol_from_key(uint64_t key) {
    return (TsRuleSymbol){(TsRuleSymbolKind)(key >> 56), (size_t)(key & UINT64_C(0x00ffffffffffffff))};
}

static bool same_symbol(TsRuleSymbol a, TsRuleSymbol b) {
    return a.kind == b.kind && a.index == b.index;
}

static TsRuleSymbol nonterminal(size_t index) {
    return (TsRuleSymbol){TS_RULE_NONTERMINAL, index};
}

static int compare_symbol(const void *left, const void *right, void *context) {
    (void)context;
    const uint64_t a = symbol_key(*(const TsRuleSymbol *)left), b = symbol_key(*(const TsRuleSymbol *)right);
    return (a > b) - (a < b);
}

static bool same_symbols(const TsRuleSymbol *a, size_t count, const TsRuleSymbol *b, size_t b_count) {
    if (count != b_count) return false;
    for (size_t i = 0; i < count; ++i)
        if (!same_symbol(a[i], b[i])) return false;
    return true;
}

static StrView variable_name(const Builder *b, size_t index) {
    return b->input->variables->items[index].name;
}

static void append_symbol(Str *out, const Builder *b, TsRuleSymbol symbol) {
    switch (symbol.kind) {
    case TS_RULE_END:
    case TS_RULE_END_OF_EXTRA:
        str_append(out, SV_LIT("EOF"));
        break;
    case TS_RULE_EXTERNAL:
        str_append(out, b->input->extracted->externals.items[symbol.index].name);
        break;
    case TS_RULE_NONTERMINAL:
        str_append(out, variable_name(b, symbol.index));
        break;
    case TS_RULE_TERMINAL: {
        const TsExtractToken *token = &b->input->extracted->tokens.items[symbol.index];
        if (token->kind != TS_EXTRACT_NAMED) str_push(out, '\'');
        str_append(out, str_view(&token->name));
        if (token->kind != TS_EXTRACT_NAMED) str_push(out, '\'');
        break;
    }
    }
}

static void append_rule_names(Str *out, const Builder *b, const Symbols *symbols) {
    for (size_t i = 0; i < symbols->len; ++i) {
        if (i) str_append(out, SV_LIT(", "));
        str_push(out, '`');
        append_symbol(out, b, symbols->items[i]);
        str_push(out, '`');
    }
}

static bool is_auxiliary(const Builder *b, size_t index) {
    return index < b->input->variables->len && b->input->variables->items[index].kind == TS_EXTRACT_AUXILIARY;
}

static bool is_done(TsLrItem item) {
    return item.step_index == item.production->steps.len;
}

static TsFlatStep previous_step(TsLrItem item) {
    return item.step_index ? item.production->steps.items[item.step_index - 1] : (TsFlatStep){0};
}

static void append_precedence(Str *out, TsFlatPrecedence precedence) {
    if (precedence.kind == TS_FLAT_PREC_INT) str_appendf(out, "%d", (int)precedence.integer);
    else {
        str_push(out, '\'');
        str_append(out, precedence.name);
        str_push(out, '\'');
    }
}

static void lookahead_symbols(const TsTokenSet *tokens, Symbols *out) {
    array_clear(out);
    for (size_t i = ts_token_next_bit(&tokens->terminals, 0); i != SIZE_MAX; i = ts_token_next_bit(&tokens->terminals, i + 1))
        array_push(out, ((TsRuleSymbol){TS_RULE_TERMINAL, i}));
    for (size_t i = ts_token_next_bit(&tokens->externals, 0); i != SIZE_MAX; i = ts_token_next_bit(&tokens->externals, i + 1))
        array_push(out, ((TsRuleSymbol){TS_RULE_EXTERNAL, i}));
    if (tokens->eof) array_push(out, ((TsRuleSymbol){TS_RULE_END, 0}));
    if (tokens->end_of_extra) array_push(out, ((TsRuleSymbol){TS_RULE_END_OF_EXTRA, 0}));
}

static void token_change(TsTokenSet *set, TsRuleSymbol symbol, bool insert) {
    TsTokenKind kind;
    switch (symbol.kind) {
    case TS_RULE_TERMINAL: kind = TS_TOKEN_TERMINAL; break;
    case TS_RULE_EXTERNAL: kind = TS_TOKEN_EXTERNAL; break;
    case TS_RULE_END: kind = TS_TOKEN_END; break;
    case TS_RULE_END_OF_EXTRA: kind = TS_TOKEN_END_OF_EXTRA; break;
    case TS_RULE_NONTERMINAL: abort();
    default: abort();
    }
    if (insert) ts_tokens_insert(set, kind, symbol.index);
    else ts_tokens_remove(set, kind, symbol.index);
}

static size_t hash_text(StrView text) { return (size_t)sv_hash(text); }

static size_t add_state(Builder *b, TsLrItemSet *items, const Symbols *preceding, const Auxiliaries *auxiliaries) {
    size_t core;
    bool added;
    const size_t index = ts_parse_state_intern(&b->index, (TsParseItemSetView){items->items, items->len}, &core, &added);
    if (!added) {
        ts_lr_item_set_free(items);
        return index;
    }
    State state = {.items = *items};
    *items = (TsLrItemSet){0};
    if (preceding->len) {
        state.preceding.items = arena_alloc(&b->memory, xmul(preceding->len, sizeof(TsRuleSymbol)));
        memcpy(state.preceding.items, preceding->items, preceding->len * sizeof(TsRuleSymbol));
        state.preceding.len = preceding->len;
    }
    if (auxiliaries->len) {
        state.auxiliaries.items = arena_alloc(&b->memory, xmul(auxiliaries->len, sizeof(Auxiliary)));
        memcpy(state.auxiliaries.items, auxiliaries->items, auxiliaries->len * sizeof(Auxiliary));
        state.auxiliaries.len = auxiliaries->len;
    }
    array_push(&b->states, state);
    ts_parse_rows_append(b->rows, index, core);
    return index;
}

static int compare_conflict(const void *left, const void *right, void *context) {
    (void)context;
    const Symbols *a = ((const ExpectedConflict *)left)->symbols, *b = ((const ExpectedConflict *)right)->symbols;
    const size_t common = a->len < b->len ? a->len : b->len;
    for (size_t i = 0; i < common; ++i) {
        const int order = compare_symbol(&a->items[i], &b->items[i], NULL);
        if (order) return order;
    }
    return (a->len > b->len) - (a->len < b->len);
}

static void init_builder(Builder *b) {
    const TsParseTableInput *input = b->input;
    arena_init(&b->memory);
    ts_parse_state_index_init(&b->index, ts_lr_read_entry, ts_lr_read_step, hash_text);
    b->inherited = arena_calloc(&b->memory, input->variables->len, sizeof(*b->inherited));
    for (size_t i = 0; i < input->variables->len; ++i) {
        const TsExtractKind kind = input->variables->items[i].kind;
        if (kind == TS_EXTRACT_NAMED || kind == TS_EXTRACT_ANONYMOUS) continue;
        const StrMap *fields = &input->summaries->items[i].fields;
        const size_t count = strmap_len(fields);
        if (!count) continue;
        StrView *names = arena_alloc(&b->memory, xmul(count, sizeof(*names)));
        size_t *order = strmap_sorted_order(fields);
        for (size_t j = 0; j < count; ++j) names[j] = strmap_key_at(fields, order[j]);
        free(order);
        b->inherited[i] = (TsInheritedFields){names, count};
    }
    b->order_count = input->grammar->precedences.len;
    b->orders = arena_calloc(&b->memory, b->order_count, sizeof(*b->orders));
    for (size_t i = 0; i < b->order_count; ++i) {
        const TsOrdering *order = &input->grammar->precedences.items[i];
        TsPrecedenceMember *members = arena_alloc(&b->memory, xmul(order->len, sizeof(*members)));
        for (size_t j = 0; j < order->len; ++j)
            members[j] = (TsPrecedenceMember){order->items[j].name, order->items[j].symbol};
        b->orders[i] = (TsPrecedenceOrder){members, order->len};
    }
    const size_t count = input->extracted->conflicts.len;
    b->conflicts = arena_calloc(&b->memory, count, sizeof(*b->conflicts));
    for (size_t i = 0; i < count; ++i) b->conflicts[i].symbols = &input->extracted->conflicts.items[i];
    sort_stable(b->conflicts, count, sizeof(*b->conflicts), compare_conflict, NULL);
    for (size_t i = 0; i < count; ++i)
        if (!b->conflict_count || compare_conflict(&b->conflicts[b->conflict_count - 1], &b->conflicts[i], NULL))
            b->conflicts[b->conflict_count++] = b->conflicts[i];
}

static void free_item_map(IntMap *map) {
    for (size_t i = 0; i < intmap_len(map); ++i) ts_lr_item_set_free(intmap_value_at(map, i));
    intmap_free(map);
}

static bool add_extra_starts(Builder *b) {
    const TsExtractSymbols *extras = &b->input->extracted->extras;
    IntMap first;
    intmap_init(&first, sizeof(TsLrItemSet));
    bool ok = true;
    for (size_t i = 0; i < extras->len && ok; ++i) {
        const TsRuleSymbol extra = extras->items[i];
        if (extra.kind != TS_RULE_NONTERMINAL) continue;
        const TsFlatProductions *productions = &b->input->flat->items[extra.index];
        for (size_t j = 0; j < productions->len; ++j) {
            const TsFlatProduction *production = &productions->items[j];
            if (!production->steps.len) {
                str_append(b->error, SV_LIT("The non-terminal extra rule `"));
                str_append(b->error, variable_name(b, extra.index));
                str_append(b->error, SV_LIT("` matches the empty string."));
                ok = false;
                break;
            }
            TsLrItemSet *set = intmap_put(&first, symbol_key(production->steps.items[0].symbol), NULL);
            TsLrEntry *entry = ts_lr_item_set_insert(set, (TsLrItem){(uint32_t)extra.index, 1, production, false});
            ts_tokens_insert(&entry->lookaheads, TS_TOKEN_END_OF_EXTRA, 0);
        }
    }
    size_t *order = intmap_sorted_order(&first);
    for (size_t i = 0; i < intmap_len(&first) && ok; ++i) {
        const TsRuleSymbol terminal = symbol_from_key(intmap_key_at(&first, order[i]));
        if (terminal.kind == TS_RULE_NONTERMINAL) {
            str_append(b->error, SV_LIT("The non-terminal rule `"));
            append_symbol(b->error, b, terminal);
            str_append(b->error, SV_LIT("` is used in a non-terminal `extra` rule, which is not allowed."));
            ok = false;
            break;
        }
        const size_t state = add_state(b, intmap_value_at(&first, order[i]), &(Symbols){0}, &(Auxiliaries){0});
        array_push(&b->extras, ((ExtraStart){terminal, state}));
    }
    free(order);
    free_item_map(&first);
    return ok;
}

static TsParsePrecedence precedence_view(TsFlatPrecedence value, const StrView *names, size_t count) {
    return (TsParsePrecedence){(TsParsePrecKind)value.kind, value.integer, value.name, names, count};
}

static Names precedence_names(const Builder *b, const Symbols *symbols) {
    Names result = {0};
    for (size_t i = 0; i < symbols->len; ++i)
        if (symbols->items[i].index < b->input->variables->len)
            array_push(&result, variable_name(b, symbols->items[i].index));
    return result;
}

static int compare_precedence(const Builder *b, TsFlatPrecedence left, TsRuleSymbol symbol, const Reduction *right) {
    const bool has_name = symbol.index < b->input->variables->len;
    const StrView name = has_name ? variable_name(b, symbol.index) : (StrView){0};
    Names names = precedence_names(b, &right->symbols);
    const int order = ts_parse_precedence_compare(precedence_view(left, &name, has_name ? 1 : 0),
                                                  precedence_view(right->precedence, names.items, names.len),
                                                  b->orders, b->order_count);
    array_free(&names);
    return order;
}

static void insert_symbol(Symbols *symbols, TsRuleSymbol symbol) {
    const size_t at = sort_lower_bound(symbols->items, symbols->len, sizeof(symbol), &symbol, compare_symbol, NULL);
    if (at < symbols->len && same_symbol(symbols->items[at], symbol)) return;
    array_reserve(symbols, symbols->len + 1);
    memmove(symbols->items + at + 1, symbols->items + at, (symbols->len - at) * sizeof(symbol));
    symbols->items[at] = symbol;
    ++symbols->len;
}

static void add_reductions(Builder *b, TsParseRowEditor *editor, const TsLrEntry *entry,
                           IntMap *reductions, TsTokenSet *conflicts, Symbols *lookaheads) {
    const TsLrItem item = entry->item;
    const TsRuleSymbol symbol = nonterminal(item.variable_index);
    const bool augmented = item.variable_index == UINT32_MAX;
    TsParseActionView action = {.kind = augmented ? TS_PARSE_ACCEPT : TS_PARSE_REDUCE};
    if (!augmented) {
        action.symbol = symbol;
        action.child_count = item.step_index;
        action.dynamic_precedence = item.production->dynamic_precedence;
        action.production_id = ts_production_info_id(b->productions, ts_lr_item_view(item), ts_lr_read_step, b->inherited);
    }
    const TsFlatStep previous = previous_step(item);
    lookahead_symbols(&entry->lookaheads, lookaheads);
    for (size_t i = 0; i < lookaheads->len; ++i) {
        const TsRuleSymbol lookahead = lookaheads->items[i];
        TsParseTerminalRow *terminal = ts_parse_row_ensure(editor, lookahead);
        Reduction *reduction = intmap_put(reductions, symbol_key(lookahead), NULL);
        if (terminal->actions.len) {
            const int order = compare_precedence(b, previous.precedence, symbol, reduction);
            if (order < 0) continue;
            if (order == 0) token_change(conflicts, lookahead, true);
            else {
                terminal->actions.len = 0;
                token_change(conflicts, lookahead, false);
                array_free(&reduction->symbols);
                *reduction = (Reduction){0};
            }
        }
        ts_parse_terminal_push(terminal, action);
        reduction->precedence = previous.precedence;
        insert_symbol(&reduction->symbols, symbol);
        if (previous.associativity == TS_RULE_ASSOC_LEFT) reduction->associativity.left = true;
        else if (previous.associativity == TS_RULE_ASSOC_RIGHT) reduction->associativity.right = true;
        else reduction->associativity.unassociated = true;
    }
}

typedef struct Interpretation {
    Str text, precedence;
} Interpretation;

static int compare_interpretation(const void *left, const void *right, void *context) {
    (void)context;
    const Interpretation *a = left, *b = right;
    const int order = sv_cmp(str_view(&a->text), str_view(&b->text));
    return order ? order : sv_cmp(str_view(&a->precedence), str_view(&b->precedence));
}

static void append_item_names(Str *out, const Builder *b, const Items *items, StrView separator) {
    uint32_t previous = UINT32_MAX;
    for (size_t i = 0; i < items->len; ++i) {
        const uint32_t variable = items->items[i]->variable_index;
        if (variable == previous) continue;
        if (previous != UINT32_MAX) str_append(out, separator);
        str_push(out, '`');
        str_append(out, variable_name(b, variable));
        str_push(out, '`');
        previous = variable;
    }
}

static void report_conflict(Builder *b, const Symbols *preceding, TsRuleSymbol lookahead,
                            const Items *items, const Symbols *actual, bool associativity) {
    Str *out = b->error;
    Str token = {0};
    append_symbol(&token, b, lookahead);
    str_append(out, SV_LIT("Unresolved conflict for symbol sequence:\n\n"));
    for (size_t i = 0; i < preceding->len; ++i) {
        str_append(out, SV_LIT("  "));
        append_symbol(out, b, preceding->items[i]);
    }
    str_append(out, SV_LIT("  •  "));
    str_append(out, str_view(&token));
    str_append(out, SV_LIT("  …\n\nPossible interpretations:\n\n"));

    Interpretation *interpretations = xcalloc(items->len, sizeof(*interpretations));
    Items shifts = {0}, reductions = {0};
    for (size_t i = 0; i < items->len; ++i) {
        const TsLrItem *item = items->items[i];
        Interpretation *entry = &interpretations[i];
        for (size_t j = 0; j + item->step_index < preceding->len; ++j) {
            str_append(&entry->text, SV_LIT("  "));
            append_symbol(&entry->text, b, preceding->items[j]);
        }
        str_append(&entry->text, SV_LIT("  ("));
        str_append(&entry->text, variable_name(b, item->variable_index));
        for (size_t j = 0; j < item->production->steps.len; ++j) {
            if (j == item->step_index) str_append(&entry->text, SV_LIT("  •"));
            str_append(&entry->text, SV_LIT("  "));
            append_symbol(&entry->text, b, item->production->steps.items[j].symbol);
        }
        str_push(&entry->text, ')');
        if (is_done(*item)) {
            str_append(&entry->text, SV_LIT("  •  "));
            str_append(&entry->text, str_view(&token));
            str_append(&entry->text, SV_LIT("  …"));
            array_push(&reductions, item);
        } else {
            array_push(&shifts, item);
        }
        const TsFlatStep previous = previous_step(*item);
        if (previous.precedence.kind != TS_FLAT_PREC_NONE) {
            str_append(&entry->precedence, SV_LIT("(precedence: "));
            append_precedence(&entry->precedence, previous.precedence);
            if (previous.associativity != TS_RULE_ASSOC_NONE) {
                str_append(&entry->precedence, SV_LIT(", associativity: "));
                str_append(&entry->precedence, previous.associativity == TS_RULE_ASSOC_LEFT ? SV_LIT("Left") : SV_LIT("Right"));
            }
            str_push(&entry->precedence, ')');
        }
    }
    sort_stable(interpretations, items->len, sizeof(*interpretations), compare_interpretation, NULL);
    for (size_t i = 0; i < items->len; ++i) {
        Interpretation *entry = &interpretations[i];
        str_appendf(out, "  %zu:", i + 1);
        str_append(out, str_view(&entry->text));
        if (entry->precedence.len) {
            str_append(out, SV_LIT("  "));
            str_append(out, str_view(&entry->precedence));
        }
        str_push(out, '\n');
        str_free(&entry->text);
        str_free(&entry->precedence);
    }
    free(interpretations);
    str_free(&token);

    str_append(out, SV_LIT("\nPossible resolutions:\n\n"));
    size_t n = 0;
    if (actual->len > 1) {
        if (shifts.len) {
            str_appendf(out, "  %zu:  Specify a higher precedence in ", ++n);
            append_item_names(out, b, &shifts, SV_LIT(" and "));
            str_append(out, SV_LIT(" than in the other rules.\n"));
        }
        for (size_t i = 0; i < reductions.len; ++i) {
            str_appendf(out, "  %zu:  Specify a higher precedence in `", ++n);
            str_append(out, variable_name(b, reductions.items[i]->variable_index));
            str_append(out, SV_LIT("` than in the other rules.\n"));
        }
    }
    if (associativity) {
        str_appendf(out, "  %zu:  Specify a left or right associativity in ", ++n);
        append_item_names(out, b, &reductions, SV_LIT(", "));
        str_push(out, '\n');
    }
    str_appendf(out, "  %zu:  Add a conflict for these rules: ", ++n);
    append_rule_names(out, b, actual);
    str_push(out, '\n');
    array_free(&shifts);
    array_free(&reductions);
}

static int compare_items(const void *left, const void *right, void *context) {
    (void)context;
    return ts_lr_item_compare(**(const TsLrItem *const *)left, **(const TsLrItem *const *)right);
}

static TsShiftDecision decide_shift(const Builder *b, const Items *items, const TsLrItemSet *set,
                                    TsRuleSymbol lookahead, const Reduction *reduction) {
    ARRAY(TsParsePrecedence) shifts = {0};
    StrView *names = xcalloc(set->len, sizeof(*names));
    uint32_t *variables = xcalloc(items->len, sizeof(*variables));
    for (size_t i = 0; i < items->len; ++i) variables[i] = items->items[i]->variable_index;
    for (size_t i = 0; i < set->len; ++i) {
        const TsLrItem item = set->items[i].item;
        const TsFlatStep *step = ts_lr_step(item);
        if (!step || !item.step_index ||
            !ts_lr_tokens_contain(&ts_lr_first_last(b->input->closure, step->symbol)->first, lookahead)) continue;
        const bool has_name = item.variable_index < b->input->variables->len;
        if (has_name) names[i] = variable_name(b, item.variable_index);
        array_push(&shifts, precedence_view(previous_step(item).precedence, &names[i], has_name ? 1 : 0));
    }
    Names reduced_names = precedence_names(b, &reduction->symbols);
    const TsParsePrecedence reduced = precedence_view(reduction->precedence, reduced_names.items, reduced_names.len);
    const TsShiftDecision result = ts_shift_conflict_decide(
        shifts.items, shifts.len, reduced, b->orders, b->order_count, variables, items->len,
        items->len && is_auxiliary(b, variables[0]), reduction->associativity);
    array_free(&reduced_names);
    array_free(&shifts);
    free(variables);
    free(names);
    return result;
}

static bool record_conflict(Builder *b, const Items *items, const Symbols *preceding,
                            const Auxiliaries *auxiliaries, TsRuleSymbol lookahead, bool associativity) {
    Symbols actual = {0};
    bool ok = true;
    for (size_t i = 0; i < items->len; ++i) {
        const size_t variable = items->items[i]->variable_index;
        const TsRuleSymbol symbol = nonterminal(variable);
        if (!is_auxiliary(b, variable)) {
            insert_symbol(&actual, symbol);
            continue;
        }
        size_t j = auxiliaries->len;
        while (j && !same_symbol(auxiliaries->items[j - 1].symbol, symbol)) --j;
        if (!j) {
            str_append(b->error, SV_LIT("internal: no parent symbols for an auxiliary symbol"));
            ok = false;
            break;
        }
        const Auxiliary *entry = &auxiliaries->items[j - 1];
        for (size_t k = 0; k < entry->parent_count; ++k) insert_symbol(&actual, entry->parents[k]);
    }
    if (ok) {
        bool matched = false;
        for (size_t i = 0; i < b->conflict_count; ++i) {
            ExpectedConflict *expected = &b->conflicts[i];
            if (same_symbols(expected->symbols->items, expected->symbols->len, actual.items, actual.len)) {
                expected->used = true;
                matched = true;
                break;
            }
        }
        if (!matched) {
            report_conflict(b, preceding, lookahead, items, &actual, associativity);
            ok = false;
        }
    }
    array_free(&actual);
    return ok;
}

static bool handle_conflict(Builder *b, TsParseRowEditor *editor, const TsLrItemSet *set, const Symbols *preceding,
                            const Auxiliaries *auxiliaries, TsRuleSymbol lookahead, const Reduction *reduction) {
    TsParseTerminalRow *entry = ts_parse_row_get(editor, lookahead);
    Items items = {0};
    for (size_t i = 0; i < set->len; ++i) {
        const TsLrEntry *candidate = &set->items[i];
        const TsLrItem *item = &candidate->item;
        if (item->variable_index == UINT32_MAX) continue;
        const TsFlatStep *step = ts_lr_step(*item);
        const bool match = step ? item->step_index &&
            ts_lr_tokens_contain(&ts_lr_first_last(b->input->closure, step->symbol)->first, lookahead)
            : ts_lr_tokens_contain(&candidate->lookaheads, lookahead);
        if (match) array_push(&items, item);
    }
    sort_stable(items.items, items.len, sizeof(*items.items), compare_items, NULL);
    size_t count = 0;
    for (size_t i = 0; i < items.len; ++i)
        if (!count || compare_items(&items.items[count - 1], &items.items[i], NULL)) items.items[count++] = items.items[i];
    items.len = count;

    bool considered_associativity = false;
    TsParseActionView *last = &array_last(&entry->actions);
    if (last->kind == TS_PARSE_SHIFT) {
        const TsShiftDecision decision = decide_shift(b, &items, set, lookahead, reduction);
        considered_associativity = decision.considered_associativity;
        switch (decision.choice) {
        case TS_SHIFT_REPEAT:
            last->is_repetition = true;
            array_free(&items);
            return true;
        case TS_SHIFT_KEEP:
            entry->actions.items[0] = *last;
            entry->actions.len = 1;
            break;
        case TS_SHIFT_REDUCE:
            --entry->actions.len;
            count = 0;
            for (size_t i = 0; i < items.len; ++i)
                if (is_done(*items.items[i])) items.items[count++] = items.items[i];
            items.len = count;
            break;
        case TS_SHIFT_UNRESOLVED:
            break;
        }
    }
    const bool ok = entry->actions.len == 1 ||
        record_conflict(b, &items, preceding, auxiliaries, lookahead, considered_associativity);
    array_free(&items);
    return ok;
}

static Auxiliary auxiliary_info(Builder *b, const TsLrItemSet *set, TsRuleSymbol symbol) {
    Symbols parents = {0};
    for (size_t i = 0; i < set->len; ++i) {
        const TsLrItem item = set->items[i].item;
        const TsFlatStep *step = ts_lr_step(item);
        if (step && same_symbol(step->symbol, symbol) && item.variable_index != UINT32_MAX &&
            !is_auxiliary(b, item.variable_index)) array_push(&parents, nonterminal(item.variable_index));
    }
    Auxiliary aux = {.symbol = symbol, .parent_count = parents.len};
    if (parents.len) {
        TsRuleSymbol *items = arena_alloc(&b->memory, xmul(parents.len, sizeof(*items)));
        memcpy(items, parents.items, parents.len * sizeof(*items));
        aux.parents = items;
    }
    array_free(&parents);
    return aux;
}

static Auxiliary get_auxiliary(Builder *b, IntMap *cache, const TsLrItemSet *set, TsRuleSymbol symbol) {
    bool added;
    Auxiliary *entry = intmap_put(cache, symbol.index, &added);
    if (added) *entry = auxiliary_info(b, set, symbol);
    return *entry;
}

static void deduplicate_auxiliaries(Auxiliaries *list) {
    size_t count = 0;
    for (size_t i = 0; i < list->len; ++i) {
        Auxiliary *entry = &list->items[i];
        if (count) {
            const Auxiliary *previous = &list->items[count - 1];
            if (same_symbol(previous->symbol, entry->symbol) &&
                same_symbols(previous->parents, previous->parent_count, entry->parents, entry->parent_count)) continue;
        }
        list->items[count++] = *entry;
    }
    list->len = count;
}

static void add_successors(Builder *b, TsParseRowEditor *editor, IntMap *successors, Symbols *preceding,
                           const Auxiliaries *auxiliaries, TsTokenSet *conflicts) {
    size_t *order = intmap_sorted_order(successors);
    for (size_t i = 0; i < intmap_len(successors); ++i) {
        const TsRuleSymbol symbol = symbol_from_key(intmap_key_at(successors, order[i]));
        array_push(preceding, symbol);
        const size_t state = add_state(b, intmap_value_at(successors, order[i]), preceding, auxiliaries);
        --preceding->len;
        if (symbol.kind == TS_RULE_NONTERMINAL) {
            ts_parse_row_set_goto(editor, (TsParseGotoView){symbol.index, state, false});
        } else {
            TsParseTerminalRow *entry = ts_parse_row_ensure(editor, symbol);
            if (entry->actions.len) token_change(conflicts, symbol, true);
            ts_parse_terminal_push(entry, (TsParseActionView){.kind = TS_PARSE_SHIFT, .state = state});
        }
    }
    free(order);
}

static bool finish_state(Builder *b, TsParseRowEditor *editor, const TsLrItemSet *set) {
    TsParseRow *row = &b->rows->items[editor->index];
    const TsExtractResult *extracted = b->input->extracted;
    if (ts_parse_row_get(editor, (TsRuleSymbol){TS_RULE_END_OF_EXTRA, 0})) {
        if (row->terminals.len > 1) {
            Symbols parents = {0};
            for (size_t i = 0; i < set->len; ++i) {
                const TsLrItem item = set->items[i].item;
                if (item.variable_index != UINT32_MAX && item.step_index) insert_symbol(&parents, nonterminal(item.variable_index));
            }
            str_append(b->error, SV_LIT("Extra rules must have unambiguous endings. Conflicting rules: "));
            for (size_t i = 0; i < parents.len; ++i) {
                if (i) str_append(b->error, SV_LIT(", "));
                str_append(b->error, variable_name(b, parents.items[i].index));
            }
            array_free(&parents);
            return false;
        }
    } else {
        for (size_t i = 0; i < b->extras.len; ++i) {
            const ExtraStart extra = b->extras.items[i];
            const TsParseActionView shift = {.kind = TS_PARSE_SHIFT, .state = extra.state};
            ts_parse_row_default_action(editor, extra.token, shift, true);
        }
        for (size_t i = 0; i < extracted->extras.len; ++i) {
            const TsRuleSymbol extra = extracted->extras.items[i];
            if (extra.kind == TS_RULE_NONTERMINAL)
                ts_parse_row_set_goto(editor, (TsParseGotoView){extra.index, 0, true});
            else ts_parse_row_default_action(editor, extra, (TsParseActionView){.kind = TS_PARSE_SHIFT_EXTRA}, true);
        }
    }
    if (extracted->has_word) {
        size_t reserved = 0;
        bool found = false;
        for (size_t i = 0; i < set->len; ++i) {
            const TsLrEntry *entry = &set->items[i];
            const TsFlatStep *step = ts_lr_step(entry->item);
            size_t id;
            if (step && same_symbol(step->symbol, extracted->word)) id = step->reserved_word_set_id;
            else if (!step && ts_lr_tokens_contain(&entry->lookaheads, extracted->word)) id = entry->following_reserved_word_set;
            else continue;
            if (!found || id > reserved) reserved = id;
            found = true;
        }
        if (found) ts_tokens_copy(&row->reserved, ts_lr_reserved(b->input->closure, reserved));
    }
    return true;
}

static bool add_actions(Builder *b, size_t index, const State *state, const TsLrItemSet *set) {
    TsParseRowEditor editor;
    ts_parse_row_editor_init(&editor, b->rows, index);
    IntMap successors, reductions, auxiliary_cache;
    intmap_init(&successors, sizeof(TsLrItemSet));
    intmap_init(&reductions, sizeof(Reduction));
    intmap_init(&auxiliary_cache, sizeof(Auxiliary));
    TsTokenSet conflicts = {0};
    Symbols preceding = {0}, lookaheads = {0};
    Auxiliaries auxiliaries = {0};
    if (state->preceding.len) {
        array_reserve(&preceding, state->preceding.len);
        memcpy(preceding.items, state->preceding.items, state->preceding.len * sizeof(*preceding.items));
        preceding.len = state->preceding.len;
    }
    if (state->auxiliaries.len) {
        array_reserve(&auxiliaries, state->auxiliaries.len);
        memcpy(auxiliaries.items, state->auxiliaries.items, state->auxiliaries.len * sizeof(*auxiliaries.items));
        auxiliaries.len = state->auxiliaries.len;
    }
    for (size_t i = 0; i < set->len; ++i) {
        const TsLrEntry *entry = &set->items[i];
        TsLrItem item = entry->item;
        const TsFlatStep *step = ts_lr_step(item);
        if (!step) {
            add_reductions(b, &editor, entry, &reductions, &conflicts, &lookaheads);
            continue;
        }
        ++item.step_index;
        const TsRuleSymbol next = step->symbol;
        if (next.kind == TS_RULE_NONTERMINAL) {
            const TsExtractKind kind = b->input->variables->items[next.index].kind;
            if (kind == TS_EXTRACT_AUXILIARY)
                array_push(&auxiliaries, get_auxiliary(b, &auxiliary_cache, set, next));
            if ((kind == TS_EXTRACT_HIDDEN || kind == TS_EXTRACT_AUXILIARY) &&
                strmap_len(&b->input->summaries->items[next.index].fields)) item.has_preceding_inherited_fields = true;
        }
        TsLrItemSet *successor = intmap_put(&successors, symbol_key(next), NULL);
        TsLrEntry *target = ts_lr_item_set_insert(successor, item);
        ts_follow_merge(&target->lookaheads, &target->following_reserved_word_set,
                        &entry->lookaheads, entry->following_reserved_word_set);
    }

    deduplicate_auxiliaries(&auxiliaries);
    add_successors(b, &editor, &successors, &preceding, &auxiliaries, &conflicts);
    lookahead_symbols(&conflicts, &lookaheads);
    bool ok = true;
    for (size_t i = 0; i < lookaheads.len && ok; ++i) {
        const TsRuleSymbol symbol = lookaheads.items[i];
        const Reduction *reduction = intmap_get(&reductions, symbol_key(symbol));
        ok = handle_conflict(b, &editor, set, &preceding, &auxiliaries, symbol, reduction);
    }
    if (ok) ok = finish_state(b, &editor, set);
    for (size_t i = 0; i < intmap_len(&reductions); ++i) {
        Reduction *reduction = intmap_value_at(&reductions, i);
        array_free(&reduction->symbols);
    }
    intmap_free(&reductions);
    intmap_free(&auxiliary_cache);
    free_item_map(&successors);
    ts_tokens_free(&conflicts);
    array_free(&preceding);
    array_free(&lookaheads);
    array_free(&auxiliaries);
    ts_parse_row_editor_free(&editor);
    return ok;
}

static void print_warnings(const Builder *b) {
    bool heading = false;
    Str line = {0};
    for (size_t i = 0; i < b->conflict_count; ++i) {
        const ExpectedConflict *conflict = &b->conflicts[i];
        if (conflict->used) continue;
        if (!heading) {
            puts("Warning: unnecessary conflicts");
            heading = true;
        }
        str_clear(&line);
        append_rule_names(&line, b, conflict->symbols);
        printf("  %s\n", line.ptr ? line.ptr : "");
    }
    str_free(&line);
}

bool ts_build_parse_table(const TsParseTableInput *input, TsParseRows *rows, TsProductionInfos *productions, Str *error) {
    Builder b = {.input = input, .rows = rows, .productions = productions, .error = error};
    str_clear(error);
    init_builder(&b);
    const Symbols no_symbols = {0};
    const Auxiliaries no_auxiliaries = {0};
    TsLrItemSet empty = {0}, start = {0};
    add_state(&b, &empty, &no_symbols, &no_auxiliaries);
    ts_tokens_insert(&ts_lr_item_set_insert(&start, ts_lr_start_item())->lookaheads, TS_TOKEN_END, 0);
    add_state(&b, &start, &no_symbols, &no_auxiliaries);

    bool ok = add_extra_starts(&b);
    for (size_t i = 0; i < b.states.len && ok; ++i) {
        const State state = b.states.items[i];
        TsLrItemSet closed = {0};
        ts_lr_close(input->closure, &state.items, &closed);
        ok = add_actions(&b, i, &state, &closed);
        ts_lr_item_set_free(&closed);
    }
    if (ok) print_warnings(&b);
    ts_parse_state_index_free(&b.index);
    for (size_t i = 0; i < b.states.len; ++i) ts_lr_item_set_free(&b.states.items[i].items);
    array_free(&b.states);
    array_free(&b.extras);
    arena_free(&b.memory);
    return ok;
}
