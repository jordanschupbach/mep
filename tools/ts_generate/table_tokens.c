#include "table_tokens.h"

#include "base/mem.h"

static bool has_length_conflict(const TsCoincidentTokens *coincident, const TsTokenConflictStatus *conflicts,
                                 size_t token) {
    const size_t count = coincident->token_count;
    for (size_t other = 0; other < count; ++other) {
        if (token == other) continue;
        const TsTokenConflictStatus status = conflicts[token * count + other];
        if (!(status.does_match_valid_continuation || status.does_match_separators)) continue;
        if (!conflicts[other * count + token].does_match_separators &&
            !ts_coincident_states(coincident, token, other)->len) return true;
    }
    return false;
}

static bool blocks_recovery(const TsCoincidentTokens *coincident, const TsTokenConflictStatus *conflicts,
                             size_t token, const bool *conflict_free) {
    const size_t count = coincident->token_count;
    for (size_t other = 0; other < count; ++other)
        if (conflict_free[other] && ts_conflict_exists(conflicts[token * count + other]) &&
            !ts_coincident_states(coincident, token, other)->len) return true;
    return false;
}

void ts_recovery_tokens(const TsCoincidentTokens *coincident, const TsTokenConflictStatus *conflicts,
                        const TsTokenSet *keywords, size_t word, TsTokenSet *out) {
    const size_t count = coincident->token_count;
    bool *conflict_free = xcalloc(count, sizeof(*conflict_free));
    for (size_t token = 0; token < count; ++token)
        conflict_free[token] = !has_length_conflict(coincident, conflicts, token);
    for (size_t token = 0; token < count; ++token)
        if (conflict_free[token] || token == word || ts_tokens_contains(keywords, TS_TOKEN_TERMINAL, token) ||
            !blocks_recovery(coincident, conflicts, token, conflict_free))
            ts_tokens_insert(out, TS_TOKEN_TERMINAL, token);
    free(conflict_free);
}

void ts_fragile_tokens(const TsTokenSet *valid, size_t count, const TsTokenConflictStatus *conflicts, TsTokenSet *out) {
    const TsTokenBits *terminals = &valid->terminals;
    for (size_t token = ts_token_next_bit(terminals, 0); token != SIZE_MAX; token = ts_token_next_bit(terminals, token + 1)) {
        for (size_t other = ts_token_next_bit(terminals, 0); other != SIZE_MAX; other = ts_token_next_bit(terminals, other + 1)) {
            if (ts_conflict_overlaps(conflicts[other * count + token])) {
                ts_tokens_insert(out, TS_TOKEN_TERMINAL, token);
                break;
            }
        }
    }
}

size_t ts_order_used_symbols(const TsTokenSet *used, const uint8_t *nonterminals, size_t nonterminal_count,
                             size_t word, TsRuleSymbol *out) {
    size_t len = 0;
    out[len++] = (TsRuleSymbol){TS_RULE_END, 0};
    if (ts_tokens_contains(used, TS_TOKEN_TERMINAL, word))
        out[len++] = (TsRuleSymbol){TS_RULE_TERMINAL, word};
    const TsTokenBits *terminals = &used->terminals;
    for (size_t t = ts_token_next_bit(terminals, 0); t != SIZE_MAX; t = ts_token_next_bit(terminals, t + 1))
        if (t != word) out[len++] = (TsRuleSymbol){TS_RULE_TERMINAL, t};
    const TsTokenBits *externals = &used->externals;
    for (size_t t = ts_token_next_bit(externals, 0); t != SIZE_MAX; t = ts_token_next_bit(externals, t + 1))
        out[len++] = (TsRuleSymbol){TS_RULE_EXTERNAL, t};
    for (size_t t = 0; t < nonterminal_count; ++t)
        if (nonterminals[t]) out[len++] = (TsRuleSymbol){TS_RULE_NONTERMINAL, t};
    return len;
}
