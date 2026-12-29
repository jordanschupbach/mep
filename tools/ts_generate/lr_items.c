#include "lr_items.h"
#include "follow_closure.h"

#include "base/mem.h"

#include <string.h>

typedef struct Addition {
    TsLrItem item;
    TsFollowInfo follow;
} Addition;
typedef ARRAY(Addition) Additions;

struct TsLrClosure {
    TsFirstLast *variables, *terminals, *externals;
    size_t variable_count, terminal_count, external_count;
    TsTokenSet *reserved;
    size_t reserved_count;
    Additions *additions;
    StrMap inline_steps;
    const TsInlineResult *inlines;
    const TsRuleSymbol *word;
};

TsLrItem ts_lr_start_item(void) {
    static TsFlatStep step = {.symbol = {TS_RULE_NONTERMINAL, 0}, .reserved_word_set_id = SIZE_MAX};
    static const TsFlatProduction production = {{&step, 1, 1}, 0};
    return (TsLrItem){UINT32_MAX, 0, &production, false};
}

TsParseItemView ts_lr_item_view(TsLrItem item) {
    return (TsParseItemView){item.variable_index, item.step_index, item.production->steps.len,
                            item.production->dynamic_precedence, item.has_preceding_inherited_fields, item.production};
}

TsFlatStep ts_lr_read_step(const void *production, size_t index) {
    return ((const TsFlatProduction *)production)->steps.items[index];
}

TsParseItemEntryView ts_lr_read_entry(const void *entries, size_t index) {
    const TsLrEntry *entry = &((const TsLrEntry *)entries)[index];
    return (TsParseItemEntryView){ts_lr_item_view(entry->item), &entry->lookaheads, entry->following_reserved_word_set};
}

const TsFlatStep *ts_lr_step(TsLrItem item) {
    return item.step_index < item.production->steps.len ? &item.production->steps.items[item.step_index] : NULL;
}

int ts_lr_item_compare(TsLrItem left, TsLrItem right) {
    return ts_parse_item_compare(ts_lr_item_view(left), ts_lr_item_view(right), ts_lr_read_step);
}

static bool token_kind(TsRuleSymbolKind symbol, TsTokenKind *kind) {
    switch (symbol) {
    case TS_RULE_TERMINAL: *kind = TS_TOKEN_TERMINAL; return true;
    case TS_RULE_EXTERNAL: *kind = TS_TOKEN_EXTERNAL; return true;
    case TS_RULE_END: *kind = TS_TOKEN_END; return true;
    case TS_RULE_END_OF_EXTRA: *kind = TS_TOKEN_END_OF_EXTRA; return true;
    case TS_RULE_NONTERMINAL: return false;
    }
    return false;
}

bool ts_lr_tokens_contain(const TsTokenSet *tokens, TsRuleSymbol symbol) {
    TsTokenKind kind;
    return token_kind(symbol.kind, &kind) && ts_tokens_contains(tokens, kind, symbol.index);
}

TsLrEntry *ts_lr_item_set_insert(TsLrItemSet *set, TsLrItem item) {
    size_t low = 0, high = set->len;
    while (low < high) {
        const size_t mid = low + (high - low) / 2;
        const int order = ts_lr_item_compare(set->items[mid].item, item);
        if (!order) return &set->items[mid];
        if (order < 0) low = mid + 1;
        else high = mid;
    }
    array_reserve(set, set->len + 1);
    memmove(set->items + low + 1, set->items + low, (set->len - low) * sizeof(*set->items));
    ++set->len;
    set->items[low] = (TsLrEntry){.item = item};
    return &set->items[low];
}

void ts_lr_item_set_free(TsLrItemSet *set) {
    for (size_t i = 0; i < set->len; ++i) ts_tokens_free(&set->items[i].lookaheads);
    array_free(set);
}

const TsFirstLast *ts_lr_first_last(const TsLrClosure *closure, TsRuleSymbol symbol) {
    switch (symbol.kind) {
    case TS_RULE_TERMINAL: return &closure->terminals[symbol.index];
    case TS_RULE_EXTERNAL: return &closure->externals[symbol.index];
    case TS_RULE_NONTERMINAL: return &closure->variables[symbol.index];
    case TS_RULE_END:
    case TS_RULE_END_OF_EXTRA: break;
    }
    abort();
    return NULL;
}

const TsTokenSet *ts_lr_reserved(const TsLrClosure *closure, size_t id) {
    return &closure->reserved[id];
}

static void singleton_sets(TsFirstLast *sets, size_t count, TsTokenKind kind) {
    for (size_t i = 0; i < count; ++i) {
        ts_tokens_insert(&sets[i].first, kind, i);
        ts_tokens_insert(&sets[i].last, kind, i);
    }
}

static void build_first_last(TsLrClosure *closure, const TsFlatGrammar *flat) {
    ARRAY(TsProductionEnds) ends = {0};
    TsProductionRange *ranges = xcalloc(flat->len, sizeof(*ranges));
    for (size_t i = 0; i < flat->len; ++i) {
        const size_t start = ends.len;
        const TsFlatProductions *productions = &flat->items[i];
        for (size_t j = 0; j < productions->len; ++j) {
            const TsFlatProduction *production = &productions->items[j];
            if (!production->steps.len) continue;
            const TsFlatStep first = production->steps.items[0];
            const TsFlatStep last = production->steps.items[production->steps.len - 1];
            array_push(&ends, ((TsProductionEnds){first.symbol, last.symbol, first.reserved_word_set_id}));
        }
        ranges[i] = (TsProductionRange){start, ends.len - start};
    }
    ts_first_last_build(ranges, flat->len, ends.items, closure->variables);
    array_free(&ends);
    free(ranges);
    singleton_sets(closure->terminals, closure->terminal_count, TS_TOKEN_TERMINAL);
    singleton_sets(closure->externals, closure->external_count, TS_TOKEN_EXTERNAL);
}

static void build_inline_index(TsLrClosure *closure, const TsFlatGrammar *flat, const TsInlineResult *inlines) {
    strmap_init(&closure->inline_steps, sizeof(const TsInlineEdge *));
    for (size_t i = 0; i < inlines->edges.len; ++i) {
        const TsInlineEdge *edge = &inlines->edges.items[i];
        const TsInlineStepId source = edge->source;
        const TsFlatProduction *production = source.variable == SIZE_MAX
            ? &inlines->productions.items[source.production] : &flat->items[source.variable].items[source.production];
        const uintptr_t key[] = {(uintptr_t)production, source.step};
        const TsInlineEdge **slot = strmap_put(&closure->inline_steps, sv_make((const char *)key, sizeof(key)), NULL);
        *slot = edge;
    }
}

static const TsInlineEdge *inline_edge(const TsLrClosure *closure, TsLrItem item) {
    const uintptr_t key[] = {(uintptr_t)item.production, item.step_index};
    const TsInlineEdge *const *slot = strmap_get(&closure->inline_steps, sv_make((const char *)key, sizeof(key)));
    return slot ? *slot : NULL;
}

static void add_closure_item(Additions *additions, TsLrItem item, const TsFollowInfo *info) {
    for (size_t i = 0; i < additions->len; ++i) {
        const Addition *entry = &additions->items[i];
        if (entry->follow.reserved == info->reserved && entry->follow.propagates == info->propagates &&
            ts_parse_item_equal(ts_lr_item_view(entry->item), ts_lr_item_view(item), ts_lr_read_step) &&
            ts_tokens_compare(&entry->follow.lookaheads, &info->lookaheads) == 0) return;
    }
    Addition entry = {.item = item, .follow = {.reserved = info->reserved, .propagates = info->propagates}};
    ts_tokens_copy(&entry.follow.lookaheads, &info->lookaheads);
    array_push(additions, entry);
}

static void build_additions(TsLrClosure *closure, const TsFlatGrammar *flat, const TsExtractSymbols *inlines) {
    ARRAY(TsFollowEdge) edges = {0};
    const size_t count = flat->len;
    TsProductionRange *ranges = xcalloc(count, sizeof(*ranges));
    bool *skip = xcalloc(count, sizeof(*skip));
    for (size_t i = 0; i < inlines->len; ++i)
        if (inlines->items[i].kind == TS_RULE_NONTERMINAL) skip[inlines->items[i].index] = true;
    for (size_t i = 0; i < count; ++i) {
        const size_t start = edges.len;
        const TsFlatProductions *productions = &flat->items[i];
        for (size_t j = 0; j < productions->len; ++j) {
            const TsFlatProduction *production = &productions->items[j];
            if (!production->steps.len || production->steps.items[0].symbol.kind != TS_RULE_NONTERMINAL) continue;
            TsFollowEdge edge = {.target = production->steps.items[0].symbol.index};
            if (production->steps.len > 1) {
                const TsFirstLast *next = ts_lr_first_last(closure, production->steps.items[1].symbol);
                edge.lookaheads = &next->first;
                edge.reserved = next->reserved;
            }
            array_push(&edges, edge);
        }
        ranges[i] = (TsProductionRange){start, edges.len - start};
    }
    TsFollowInfo *follow = xcalloc(count, sizeof(*follow));
    for (size_t i = 0; i < count; ++i) {
        ts_follow_closure(ranges, count, edges.items, i, follow);
        Additions *additions = &closure->additions[i];
        for (size_t j = 0; j < count; ++j) {
            if (!follow[j].present || skip[j]) continue;
            const TsFlatProductions *productions = &flat->items[j];
            for (size_t k = 0; k < productions->len; ++k) {
                TsLrItem item = {(uint32_t)j, 0, &productions->items[k], false};
                const TsInlineEdge *edge = inline_edge(closure, item);
                if (edge) {
                    for (size_t m = 0; m < edge->productions.len; ++m) {
                        item.production = &closure->inlines->productions.items[edge->productions.items[m]];
                        add_closure_item(additions, item, &follow[j]);
                    }
                } else {
                    add_closure_item(additions, item, &follow[j]);
                }
            }
        }
    }
    ts_follow_info_clear(follow, count);
    free(follow);
    free(skip);
    free(ranges);
    array_free(&edges);
}

TsLrClosure *ts_lr_closure_new(const TsFlatGrammar *flat, const TsInlineResult *inlines, const TsExtractResult *extracted) {
    TsLrClosure *closure = xcalloc(1, sizeof(*closure));
    closure->variable_count = flat->len;
    closure->terminal_count = extracted->tokens.len;
    closure->external_count = extracted->externals.len;
    closure->inlines = inlines;
    closure->word = extracted->has_word ? &extracted->word : NULL;
    closure->variables = xcalloc(flat->len, sizeof(*closure->variables));
    closure->terminals = xcalloc(closure->terminal_count, sizeof(*closure->terminals));
    closure->externals = xcalloc(closure->external_count, sizeof(*closure->externals));
    closure->additions = xcalloc(flat->len, sizeof(*closure->additions));
    closure->reserved_count = extracted->reserved.len ? extracted->reserved.len : 1;
    closure->reserved = xcalloc(closure->reserved_count, sizeof(*closure->reserved));
    for (size_t i = 0; i < extracted->reserved.len; ++i) {
        const TsExtractSymbols *symbols = &extracted->reserved.items[i];
        for (size_t j = 0; j < symbols->len; ++j) {
            const TsRuleSymbol symbol = symbols->items[j];
            TsTokenKind kind;
            if (!token_kind(symbol.kind, &kind)) abort();
            ts_tokens_insert(&closure->reserved[i], kind, symbol.index);
        }
    }
    build_first_last(closure, flat);
    build_inline_index(closure, flat, inlines);
    build_additions(closure, flat, &extracted->inlines);
    return closure;
}

void ts_lr_closure_free(TsLrClosure *closure) {
    for (size_t i = 0; i < closure->variable_count; ++i) {
        Additions *additions = &closure->additions[i];
        for (size_t j = 0; j < additions->len; ++j) ts_tokens_free(&additions->items[j].follow.lookaheads);
        array_free(additions);
    }
    free(closure->additions);
    ts_first_last_free(closure->variables, closure->variable_count);
    ts_first_last_free(closure->terminals, closure->terminal_count);
    ts_first_last_free(closure->externals, closure->external_count);
    free(closure->variables);
    free(closure->terminals);
    free(closure->externals);
    for (size_t i = 0; i < closure->reserved_count; ++i) ts_tokens_free(&closure->reserved[i]);
    free(closure->reserved);
    strmap_free(&closure->inline_steps);
    free(closure);
}

static void close_item(const TsLrClosure *closure, TsLrItemSet *set, const TsLrEntry *entry, TsLrItem item) {
    const TsFlatStep *step = ts_lr_step(item);
    if (step && step->symbol.kind == TS_RULE_NONTERMINAL) {
        const TsTokenSet *following = &entry->lookaheads;
        size_t reserved = entry->following_reserved_word_set;
        if (item.step_index + 1 < item.production->steps.len) {
            const TsFirstLast *next = ts_lr_first_last(closure, item.production->steps.items[item.step_index + 1].symbol);
            following = &next->first;
            reserved = next->reserved;
        }
        const Additions *additions = &closure->additions[step->symbol.index];
        for (size_t i = 0; i < additions->len; ++i) {
            const Addition *addition = &additions->items[i];
            TsLrEntry *target = ts_lr_item_set_insert(set, addition->item);
            ts_follow_apply(&target->lookaheads, &target->following_reserved_word_set, &addition->follow.lookaheads,
                            addition->follow.reserved, addition->follow.propagates ? following : NULL, reserved, closure->word);
        }
    }
    TsLrEntry *target = ts_lr_item_set_insert(set, item);
    ts_follow_merge(&target->lookaheads, &target->following_reserved_word_set,
                    &entry->lookaheads, entry->following_reserved_word_set);
}

void ts_lr_close(const TsLrClosure *closure, const TsLrItemSet *source, TsLrItemSet *out) {
    TsLrItemSet result = {0};
    for (size_t i = 0; i < source->len; ++i) {
        const TsLrEntry *entry = &source->items[i];
        TsLrItem item = entry->item;
        const TsInlineEdge *edge = inline_edge(closure, item);
        if (edge) {
            for (size_t j = 0; j < edge->productions.len; ++j) {
                item.production = &closure->inlines->productions.items[edge->productions.items[j]];
                close_item(closure, &result, entry, item);
            }
        } else {
            close_item(closure, &result, entry, item);
        }
    }
    ts_lr_item_set_free(out);
    *out = result;
}
