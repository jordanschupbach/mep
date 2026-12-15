#include "parse_row_lex.h"
#include "table_tokens.h"

#include "base/mem.h"

static void mark_fragile(TsParseRow *row, const TsTokenSet *valid, const TsParseRowLexInput *input) {
    TsTokenSet fragile = {0};
    ts_fragile_tokens(valid, input->token_count, input->conflicts, &fragile);
    for (size_t i = 0; i < row->terminals.len; ++i) {
        TsParseTerminalRow *entry = &row->terminals.items[i];
        if (entry->symbol.kind == TS_RULE_TERMINAL &&
            ts_tokens_contains(&fragile, TS_TOKEN_TERMINAL, entry->symbol.index))
            entry->reusable = false;
    }
    ts_tokens_free(&fragile);
}

void ts_parse_rows_build_lex(TsParseRows *rows, const TsParseRowLexInput *input, TsLexTables *lex,
                             TsExternalLexStates *external) {
    TsTokenSet *tokens = xcalloc(rows->len, sizeof(*tokens));
    TsLexParseState *states = xcalloc(rows->len, sizeof(*states));
    size_t *starts = xcalloc(rows->len, sizeof(*starts));
    ts_external_lex_free(external);
    ts_external_lex_init(external, input->token_count, input->internal_tokens, input->external_count);

    for (size_t i = 0; i < rows->len; ++i) {
        TsParseRow *row = &rows->items[i];
        TsTokenSet *valid = &tokens[i];
        row->end_of_extra = false;
        for (size_t j = 0; j < row->terminals.len; ++j) {
            const TsRuleSymbol symbol = row->terminals.items[j].symbol;
            if (symbol.kind == TS_RULE_TERMINAL) ts_tokens_insert(valid, TS_TOKEN_TERMINAL, symbol.index);
            else if (symbol.kind == TS_RULE_EXTERNAL) ts_tokens_insert(valid, TS_TOKEN_EXTERNAL, symbol.index);
            else if (symbol.kind == TS_RULE_END) ts_tokens_insert(valid, TS_TOKEN_END, 0);
            else if (symbol.kind == TS_RULE_END_OF_EXTRA) row->end_of_extra = true;
        }
        row->external_lex_state_id = input->external_count ? ts_external_lex_add_state(external, valid) : 0;
        mark_fragile(row, valid, input);
        states[i] = (TsLexParseState){valid, &row->reserved};
    }

    ts_lex_tables_build(input->nfa, input->tokens, input->token_count, states, rows->len, input->keywords,
                        input->word, input->coincident, input->conflicts, starts, lex);
    for (size_t i = 0; i < rows->len; ++i) {
        rows->items[i].lex_state_id = starts[i];
        ts_tokens_free(&tokens[i]);
    }
    free(starts);
    free(states);
    free(tokens);
}
