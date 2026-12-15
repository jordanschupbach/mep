#include "lex_tables.h"
#include "minimize_lex.h"
#include "base/mem.h"

void ts_lex_tables_free(TsLexTables *tables) {
    ts_lex_dfa_states_free(&tables->main);
    ts_lex_dfa_states_free(&tables->keyword);
    ts_lex_large_sets_free(&tables->large_sets);
}

void ts_lex_tables_build(const TsNfa *nfa, const TsConflictToken *tokens, size_t token_count,
                         const TsLexParseState *states, size_t state_count, const TsTokenSet *keywords,
                         const TsRuleSymbol *word, const TsCoincidentTokens *coincident,
                         const TsTokenConflictStatus *conflicts, size_t *starts, TsLexTables *tables) {
    TsLexTables result = {0};
    TsLexDfa dfa;
    ts_lex_dfa_init(&dfa, nfa, tokens);
    if (word) {
        ts_lex_dfa_add_tokens(&dfa, keywords);
        result.keyword = dfa.states;
        dfa.states = (TsLexDfaStates){0};
        ts_lex_dfa_reset(&dfa);
    }

    TsLexGroups groups = {0};
    for (size_t i = 0; i < state_count; ++i)
        ts_lex_groups_add(&groups, i, states[i].valid, states[i].reserved, keywords, word, coincident, conflicts);
    for (size_t i = 0; i < groups.len; ++i) {
        const TsLexGroup *group = &groups.items[i];
        const size_t start = ts_lex_dfa_add_tokens(&dfa, &group->tokens);
        for (size_t j = 0; j < group->parse_states.len; ++j) starts[group->parse_states.items[j]] = start;
    }
    ts_lex_groups_free(&groups);

    size_t *new_ids = xmalloc(xmul(dfa.states.len, sizeof(*new_ids)));
    ts_lex_dfa_minimize(&dfa, new_ids);
    for (size_t i = 0; i < state_count; ++i) starts[i] = new_ids[starts[i]];
    free(new_ids);
    result.main = dfa.states;
    dfa.states = (TsLexDfaStates){0};

    ts_lex_dfa_large_sets(&dfa, token_count, &result.large_sets);
    ts_lex_dfa_free(&dfa);
    ts_lex_tables_free(tables);
    *tables = result;
}
