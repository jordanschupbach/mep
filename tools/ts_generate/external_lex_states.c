#include "external_lex_states.h"

#include "base/mem.h"

void ts_external_lex_init(TsExternalLexStates *table, size_t terminal_count, const size_t *internal_tokens,
                          size_t external_count) {
    *table = (TsExternalLexStates){0};
    table->by_internal = xmalloc(xmul(terminal_count, sizeof(*table->by_internal)));
    for (size_t i = 0; i < terminal_count; ++i) table->by_internal[i] = SIZE_MAX;
    for (size_t i = 0; i < external_count; ++i)
        if (internal_tokens[i] != SIZE_MAX) table->by_internal[internal_tokens[i]] = i;
    array_push(&table->states, (TsTokenSet){0});
}

void ts_external_lex_free(TsExternalLexStates *table) {
    for (size_t i = 0; i < table->states.len; ++i) ts_tokens_free(&table->states.items[i]);
    array_free(&table->states);
    free(table->by_internal);
    *table = (TsExternalLexStates){0};
}

size_t ts_external_lex_add_state(TsExternalLexStates *table, const TsTokenSet *tokens) {
    TsTokenSet external = {0};
    const TsTokenBits *externals = &tokens->externals;
    for (size_t t = ts_token_next_bit(externals, 0); t != SIZE_MAX; t = ts_token_next_bit(externals, t + 1))
        ts_tokens_insert(&external, TS_TOKEN_EXTERNAL, t);
    const TsTokenBits *terminals = &tokens->terminals;
    for (size_t t = ts_token_next_bit(terminals, 0); t != SIZE_MAX; t = ts_token_next_bit(terminals, t + 1)) {
        const size_t external_index = table->by_internal[t];
        if (external_index != SIZE_MAX) ts_tokens_insert(&external, TS_TOKEN_EXTERNAL, external_index);
    }
    for (size_t i = 0; i < table->states.len; ++i) {
        if (ts_tokens_compare(&table->states.items[i], &external) == 0) {
            ts_tokens_free(&external);
            return i;
        }
    }
    const size_t id = table->states.len;
    array_push(&table->states, external);
    return id;
}
