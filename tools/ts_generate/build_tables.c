#include "build_tables_c.h"
#include "following_tokens.h"
#include "identify_keywords.h"
#include "table_tokens.h"

#include "base/mem.h"

static void add_following(const TsFlatProductions *productions, const TsBuildTablesInput *input,
                          TsTokenSet *const *following) {
    for (size_t i = 0; i < productions->len; ++i) {
        const TsFlatProduction *production = &productions->items[i];
        for (size_t j = 1; j < production->steps.len; ++j) {
            const TsRuleSymbol left = production->steps.items[j - 1].symbol;
            const TsRuleSymbol right = production->steps.items[j].symbol;
            const TsFollowingSets sets = input->read_following(input->following_context, left, right);
            ts_following_add_step(following, sets.last, sets.first, sets.reserved);
        }
    }
}

static void build_conflicts(const TsBuildTablesInput *input, const TsConflictToken *tokens,
                            TsTokenConflictStatus *conflicts) {
    const size_t count = input->lexical->tokens.len;
    TsTokenSet *sets = xcalloc(count, sizeof(*sets));
    TsTokenSet **following = xcalloc(count, sizeof(*following));
    const TsTokenSet **borrowed = xcalloc(count, sizeof(*borrowed));
    for (size_t i = 0; i < count; ++i) following[i] = &sets[i];
    for (size_t i = 0; i < input->flat->len; ++i)
        add_following(&input->flat->items[i], input, following);
    add_following(&input->inlines->productions, input, following);
    TsTokenSet extras = {0};
    for (size_t i = 0; i < input->extracted->extras.len; ++i) {
        const TsRuleSymbol symbol = input->extracted->extras.items[i];
        if (symbol.kind == TS_RULE_TERMINAL) ts_tokens_insert(&extras, TS_TOKEN_TERMINAL, symbol.index);
    }
    ts_following_add_extras(following, count, &extras);
    for (size_t i = 0; i < count; ++i) borrowed[i] = following[i];
    ts_conflict_build(&input->lexical->nfa, tokens, borrowed, count, conflicts);
    ts_tokens_free(&extras);
    for (size_t i = 0; i < count; ++i) ts_tokens_free(&sets[i]);
    free(borrowed);
    free(following);
    free(sets);
}

static void build_coincident(const TsParseRows *rows, size_t token_count, TsCoincidentTokens *coincident) {
    ts_coincident_init(coincident, token_count);
    for (size_t i = 0; i < rows->len; ++i) {
        TsTokenSet tokens = {0};
        const TsParseRow *row = &rows->items[i];
        for (size_t j = 0; j < row->terminals.len; ++j) {
            const TsRuleSymbol symbol = row->terminals.items[j].symbol;
            if (symbol.kind == TS_RULE_TERMINAL) ts_tokens_insert(&tokens, TS_TOKEN_TERMINAL, symbol.index);
        }
        ts_coincident_add_state(coincident, i, &tokens);
        ts_tokens_free(&tokens);
    }
}

static void identify_keywords(const TsBuildTablesInput *input, const TsParseRows *rows,
                              const TsTokenConflictStatus *conflicts, const TsCoincidentTokens *coincident,
                              TsTokenSet *keywords) {
    if (!input->extracted->has_word) return;
    const TsRuleSymbol word = input->extracted->word;
    const size_t count = input->lexical->tokens.len;
    uint32_t *starts = xmalloc(xmul(count, sizeof(*starts)));
    uint8_t *with_word = xcalloc(rows->len, sizeof(*with_word));
    for (size_t i = 0; i < count; ++i) starts[i] = input->lexical->tokens.items[i].token.start_state;
    for (size_t i = 0; i < rows->len; ++i) with_word[i] = ts_parse_row_has_terminal(&rows->items[i], word);
    ts_identify_keywords(&input->lexical->nfa, starts, word.index, conflicts, coincident, with_word, keywords);
    free(with_word);
    free(starts);
}

static void populate_error_state(TsParseRows *rows, const TsExtractResult *extracted,
                                 const TsCoincidentTokens *coincident, const TsTokenConflictStatus *conflicts,
                                 const TsTokenSet *keywords) {
    const size_t word = extracted->has_word && extracted->word.kind == TS_RULE_TERMINAL ? extracted->word.index : SIZE_MAX;
    TsTokenSet recovery = {0};
    ts_recovery_tokens(coincident, conflicts, keywords, word, &recovery);
    TsParseRowEditor editor;
    ts_parse_row_editor_init(&editor, rows, 0);
    const TsParseActionView recover = {.kind = TS_PARSE_RECOVER};
    for (size_t i = ts_token_next_bit(&recovery.terminals, 0); i != SIZE_MAX;
         i = ts_token_next_bit(&recovery.terminals, i + 1))
        ts_parse_row_default_action(&editor, (TsRuleSymbol){TS_RULE_TERMINAL, i}, recover, false);
    for (size_t i = 0; i < extracted->externals.len; ++i)
        if (!extracted->externals.items[i].has_symbol)
            ts_parse_row_default_action(&editor, (TsRuleSymbol){TS_RULE_EXTERNAL, i}, recover, false);
    TsParseTerminalRow *end = ts_parse_row_ensure(&editor, (TsRuleSymbol){TS_RULE_END, 0});
    end->actions.len = 0;
    end->reusable = false;
    ts_parse_terminal_push(end, recover);
    ts_parse_row_editor_free(&editor);
    ts_tokens_free(&recovery);
}

static void used_symbols(const TsParseRows *rows, const TsBuildTablesInput *input, TsExtractSymbols *symbols) {
    TsTokenSet used = {0};
    const size_t count = input->variables->len;
    uint8_t *nonterminals = xcalloc(count, sizeof(*nonterminals));
    for (size_t i = 0; i < rows->len; ++i) {
        const TsParseRow *row = &rows->items[i];
        for (size_t j = 0; j < row->terminals.len; ++j) {
            const TsRuleSymbol symbol = row->terminals.items[j].symbol;
            if (symbol.kind == TS_RULE_TERMINAL) ts_tokens_insert(&used, TS_TOKEN_TERMINAL, symbol.index);
            else if (symbol.kind == TS_RULE_EXTERNAL) ts_tokens_insert(&used, TS_TOKEN_EXTERNAL, symbol.index);
        }
        for (size_t j = 0; j < row->gotos.len; ++j) nonterminals[row->gotos.items[j].symbol] = true;
    }
    const size_t word = input->extracted->has_word ? input->extracted->word.index : SIZE_MAX;
    array_reserve(symbols, 1 + ts_tokens_count(&used) + count);
    symbols->len = ts_order_used_symbols(&used, nonterminals, count, word, symbols->items);
    ts_tokens_free(&used);
    free(nonterminals);
}

static void exclude_nonterminal(uint8_t *eligible, TsRuleSymbol symbol) {
    if (symbol.kind == TS_RULE_NONTERMINAL) eligible[symbol.index] = false;
}

static void minimize(const TsBuildTablesInput *input, TsParseRows *rows, const TsTokenSet *keywords,
                     const TsTokenConflictStatus *conflicts, const TsRuleSymbol *word, const size_t *internal) {
    TsTokenSet partners = {0};
    for (size_t i = 0; i < input->extracted->externals.len; ++i)
        if (internal[i] != SIZE_MAX) ts_tokens_insert(&partners, TS_TOKEN_TERMINAL, internal[i]);
    const size_t count = input->variables->len;
    uint8_t *eligible = xcalloc(count, sizeof(*eligible));
    for (size_t i = 0; i < count; ++i) eligible[i] = input->variables->items[i].kind != TS_EXTRACT_NAMED;
    for (size_t i = 0; i < input->aliases->len; ++i) exclude_nonterminal(eligible, input->aliases->items[i].symbol);
    for (size_t i = 0; i < input->extracted->supertypes.len; ++i)
        exclude_nonterminal(eligible, input->extracted->supertypes.items[i]);
    for (size_t i = 0; i < input->extracted->extras.len; ++i)
        exclude_nonterminal(eligible, input->extracted->extras.items[i]);
    for (size_t i = 0; i < input->flat->len; ++i) {
        const TsFlatProductions *productions = &input->flat->items[i];
        for (size_t j = 0; j < productions->len; ++j) {
            const TsFlatProduction *production = &productions->items[j];
            for (size_t k = 0; k < production->steps.len; ++k) {
                const TsFlatStep *step = &production->steps.items[k];
                if (step->has_alias) exclude_nonterminal(eligible, step->symbol);
            }
        }
    }
    const TsParseMinimizeInput context = {keywords, &partners, conflicts, input->lexical->tokens.len, word, eligible, count};
    ts_minimize_parse(rows, &context);
    free(eligible);
    ts_tokens_free(&partners);
}

void ts_build_tables(const TsBuildTablesInput *input, TsParseRows *rows, TsExtractSymbols *symbols,
                     TsLexTables *lex, TsExternalLexStates *external) {
    const TsExtractResult *extracted = input->extracted;
    const size_t count = input->lexical->tokens.len;
    TsConflictToken *tokens = xcalloc(count, sizeof(*tokens));
    for (size_t i = 0; i < count; ++i) {
        const TsLexToken token = input->lexical->tokens.items[i].token;
        tokens[i] = (TsConflictToken){token.start_state, token.implicit_precedence};
    }
    TsTokenConflictStatus *conflicts = xcalloc(xmul(count, count), sizeof(*conflicts));
    build_conflicts(input, tokens, conflicts);
    TsCoincidentTokens coincident = {0};
    build_coincident(rows, count, &coincident);
    TsTokenSet keywords = {0};
    identify_keywords(input, rows, conflicts, &coincident, &keywords);
    populate_error_state(rows, extracted, &coincident, conflicts, &keywords);
    used_symbols(rows, input, symbols);

    const size_t external_count = extracted->externals.len;
    size_t *internal = xmalloc(xmul(external_count, sizeof(*internal)));
    for (size_t i = 0; i < external_count; ++i) {
        const TsExtractExternal token = extracted->externals.items[i];
        internal[i] = token.has_symbol ? token.symbol.index : SIZE_MAX;
    }
    const TsRuleSymbol *word = extracted->has_word ? &extracted->word : NULL;
    minimize(input, rows, &keywords, conflicts, word, internal);
    const TsParseRowLexInput lex_input = {
        &input->lexical->nfa, tokens, count, &keywords, word, &coincident, conflicts, internal, external_count,
    };
    ts_parse_rows_build_lex(rows, &lex_input, lex, external);

    free(internal);
    ts_tokens_free(&keywords);
    ts_coincident_free(&coincident);
    free(conflicts);
    free(tokens);
}
