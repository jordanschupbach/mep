#include "coincident_tokens.h"

#include "base/mem.h"

void ts_coincident_init(TsCoincidentTokens *index, size_t token_count) {
    *index = (TsCoincidentTokens){
        .token_count = token_count,
        .entries = xcalloc(xmul(token_count, token_count), sizeof(*index->entries)),
    };
}

void ts_coincident_free(TsCoincidentTokens *index) {
    const size_t count = index->token_count * index->token_count;
    for (size_t i = 0; i < count; ++i) array_free(&index->entries[i]);
    free(index->entries);
    *index = (TsCoincidentTokens){0};
}

void ts_coincident_add_state(TsCoincidentTokens *index, size_t state, const TsTokenSet *tokens) {
    const TsTokenBits *terminals = &tokens->terminals;
    for (size_t a = ts_token_next_bit(terminals, 0); a != SIZE_MAX; a = ts_token_next_bit(terminals, a + 1)) {
        for (size_t b = a; b != SIZE_MAX; b = ts_token_next_bit(terminals, b + 1))
            array_push(&index->entries[a * index->token_count + b], state);
    }
}

const TsCoincidentStates *ts_coincident_states(const TsCoincidentTokens *index, size_t a, size_t b) {
    if (a > b) return &index->entries[b * index->token_count + a];
    return &index->entries[a * index->token_count + b];
}
