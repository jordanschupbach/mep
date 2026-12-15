#include "following_tokens.h"

void ts_following_add_step(TsTokenSet *const *rows, const TsTokenSet *last, const TsTokenSet *first,
                           const TsTokenSet *reserved_first) {
    const TsTokenBits *terminals = &last->terminals;
    for (size_t t = ts_token_next_bit(terminals, 0); t != SIZE_MAX; t = ts_token_next_bit(terminals, t + 1)) {
        ts_tokens_union_terminals(rows[t], first);
        if (reserved_first) ts_tokens_union_terminals(rows[t], reserved_first);
    }
}

void ts_following_add_extras(TsTokenSet *const *rows, size_t count, const TsTokenSet *extras) {
    if (ts_token_next_bit(&extras->terminals, 0) == SIZE_MAX) return;

    TsTokenSet all_tokens = {0};
    for (size_t t = 0; t < count; ++t) ts_tokens_insert(&all_tokens, TS_TOKEN_TERMINAL, t);
    for (size_t t = 0; t < count; ++t) {
        if (ts_tokens_contains(extras, TS_TOKEN_TERMINAL, t)) ts_tokens_copy(rows[t], &all_tokens);
        else ts_tokens_union_terminals(rows[t], extras);
    }
    ts_tokens_free(&all_tokens);
}
