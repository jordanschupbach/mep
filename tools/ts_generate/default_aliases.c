#include "default_aliases.h"

#include "base/mem.h"

typedef struct Alias {
    StrView value;
    bool named;
} Alias;

typedef struct AliasCount {
    Alias alias;
    size_t count;
} AliasCount;

typedef struct SymbolStatus {
    ARRAY(AliasCount) aliases;
    Alias selected;
    bool has_default, appears_unaliased, inlined;
} SymbolStatus;

typedef struct StatusTable {
    SymbolStatus *terminals, *nonterminals, *externals;
    size_t terminal_count, nonterminal_count, external_count;
} StatusTable;

static SymbolStatus *status_for(const StatusTable *table, TsRuleSymbol symbol) {
    switch (symbol.kind) {
        case TS_RULE_TERMINAL:
            return symbol.index < table->terminal_count ? &table->terminals[symbol.index] : NULL;
        case TS_RULE_NONTERMINAL:
            return symbol.index < table->nonterminal_count ? &table->nonterminals[symbol.index] : NULL;
        case TS_RULE_EXTERNAL:
            return symbol.index < table->external_count ? &table->externals[symbol.index] : NULL;
        default:
            return NULL;
    }
}

static bool alias_equal(Alias a, Alias b) { return a.named == b.named && sv_eq(a.value, b.value); }

static Alias alias_for(const TsFlatStep *step) { return (Alias){step->alias, step->alias_named}; }

static void count_alias(SymbolStatus *status, Alias alias) {
    for (size_t i = 0; i < status->aliases.len; ++i) {
        AliasCount *entry = &status->aliases.items[i];
        if (alias_equal(entry->alias, alias)) {
            ++entry->count;
            return;
        }
    }
    array_push(&status->aliases, ((AliasCount){alias, 1}));
}

static bool collect_status(const StatusTable *table, const TsFlatGrammar *grammar, TsAliasGrammar inputs) {
    for (size_t i = 0; i < inputs.inline_count; ++i) {
        SymbolStatus *status = status_for(table, inputs.inlines[i]);
        if (status) status->inlined = true;
    }
    for (size_t i = 0; i < grammar->len; ++i) {
        const TsFlatProductions *productions = &grammar->items[i];
        for (size_t j = 0; j < productions->len; ++j) {
            const TsFlatProduction *production = &productions->items[j];
            for (size_t k = 0; k < production->steps.len; ++k) {
                const TsFlatStep *step = &production->steps.items[k];
                SymbolStatus *status = status_for(table, step->symbol);
                if (!status) return false;
                if (status->inlined) continue;
                if (step->has_alias) count_alias(status, alias_for(step));
                else status->appears_unaliased = true;
            }
        }
    }
    for (size_t i = 0; i < inputs.extra_count; ++i) {
        SymbolStatus *status = status_for(table, inputs.extras[i]);
        if (!status) return false;
        status->appears_unaliased = true;
    }
    return true;
}

static void choose_defaults(SymbolStatus *statuses, size_t count, TsRuleSymbolKind kind, TsDefaultAliases *out) {
    for (size_t i = 0; i < count; ++i) {
        SymbolStatus *status = &statuses[i];
        if (status->appears_unaliased || !status->aliases.len) continue;
        size_t best = 0;
        for (size_t j = 1; j < status->aliases.len; ++j)
            if (status->aliases.items[j].count > status->aliases.items[best].count) best = j;
        status->selected = status->aliases.items[best].alias;
        status->has_default = true;
        array_push(out, ((TsDefaultAlias){{kind, i}, status->selected.value, status->selected.named}));
    }
}

static bool has_matching_default(const StatusTable *table, const TsFlatStep *step) {
    const SymbolStatus *status = status_for(table, step->symbol);
    return status->has_default && alias_equal(status->selected, alias_for(step));
}

static bool alternative_needs_alias(const StatusTable *table, const TsFlatProductions *productions,
                                    size_t production_index, size_t step_index, Alias alias) {
    for (size_t i = 0; i < productions->len; ++i) {
        const TsFlatProduction *other = &productions->items[i];
        if (i == production_index || step_index >= other->steps.len) continue;
        const TsFlatStep *step = &other->steps.items[step_index];
        if (step->has_alias && alias_equal(alias_for(step), alias) && !has_matching_default(table, step)) return true;
    }
    return false;
}

static void clear_redundant_aliases(const StatusTable *table, TsFlatGrammar *grammar) {
    ARRAY(TsFlatStep *) redundant = ARRAY_INIT;
    for (size_t i = 0; i < grammar->len; ++i) {
        TsFlatProductions *productions = &grammar->items[i];
        for (size_t j = 0; j < productions->len; ++j) {
            TsFlatProduction *production = &productions->items[j];
            for (size_t k = 0; k < production->steps.len; ++k) {
                TsFlatStep *step = &production->steps.items[k];
                if (step->has_alias && has_matching_default(table, step) &&
                    !alternative_needs_alias(table, productions, j, k, alias_for(step)))
                    array_push(&redundant, step);
            }
        }
        for (size_t j = 0; j < redundant.len; ++j) redundant.items[j]->has_alias = false;
        array_clear(&redundant);
    }
    array_free(&redundant);
}

static void free_status(SymbolStatus *status, size_t count) {
    for (size_t i = 0; i < count; ++i) array_free(&status[i].aliases);
    free(status);
}

bool tsgen_extract_default_aliases(TsFlatGrammar *grammar, TsAliasGrammar inputs, TsDefaultAliases *out, Str *error) {
    StatusTable table = {
        .terminal_count = inputs.terminal_count,
        .nonterminal_count = grammar->len,
        .external_count = inputs.external_count,
        .terminals = xcalloc(inputs.terminal_count, sizeof(SymbolStatus)),
        .nonterminals = xcalloc(grammar->len, sizeof(SymbolStatus)),
        .externals = xcalloc(inputs.external_count, sizeof(SymbolStatus)),
    };
    const bool ok = collect_status(&table, grammar, inputs);
    if (ok) {
        array_clear(out);
        choose_defaults(table.terminals, table.terminal_count, TS_RULE_TERMINAL, out);
        choose_defaults(table.nonterminals, table.nonterminal_count, TS_RULE_NONTERMINAL, out);
        choose_defaults(table.externals, table.external_count, TS_RULE_EXTERNAL, out);
        clear_redundant_aliases(&table, grammar);
    } else {
        str_clear(error);
        str_append(error, SV_LIT("Unexpected end token"));
    }
    free_status(table.terminals, table.terminal_count);
    free_status(table.nonterminals, table.nonterminal_count);
    free_status(table.externals, table.external_count);
    return ok;
}
