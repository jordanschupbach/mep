#include "lex_groups.h"

static bool can_add(size_t token, const TsTokenSet *other, const TsCoincidentTokens *coincident,
                    const TsTokenConflictStatus *conflicts) {
    const size_t count = coincident->token_count;
    const TsTokenBits *terminals = &other->terminals;
    for (size_t i = ts_token_next_bit(terminals, 0); i != SIZE_MAX; i = ts_token_next_bit(terminals, i + 1)) {
        const TsTokenConflictStatus status = conflicts[token * count + i];
        if (ts_conflict_exists(status) || status.matches_prefix) return false;
        if ((ts_conflict_overlaps(status) || ts_conflict_overlaps(conflicts[i * count + token])) &&
            ts_coincident_states(coincident, token, i)->len == 0) return false;
    }
    return true;
}

static bool can_merge(const TsTokenSet *left, const TsTokenSet *right, const TsCoincidentTokens *coincident,
                      const TsTokenConflictStatus *conflicts) {
    for (size_t i = 0; i < coincident->token_count; ++i) {
        const bool in_left = ts_tokens_contains(left, TS_TOKEN_TERMINAL, i);
        const bool in_right = ts_tokens_contains(right, TS_TOKEN_TERMINAL, i);
        if (in_left != in_right && !can_add(i, in_left ? right : left, coincident, conflicts)) return false;
    }
    return true;
}

static void add_tokens(TsTokenSet *tokens, const TsTokenSet *source, const TsTokenSet *keywords,
                       const TsRuleSymbol *word) {
    const TsTokenBits *terminals = &source->terminals;
    for (size_t i = ts_token_next_bit(terminals, 0); i != SIZE_MAX; i = ts_token_next_bit(terminals, i + 1)) {
        if (!ts_tokens_contains(keywords, TS_TOKEN_TERMINAL, i)) {
            ts_tokens_insert(tokens, TS_TOKEN_TERMINAL, i);
        } else if (word) {
            if (word->kind == TS_RULE_TERMINAL) ts_tokens_insert(tokens, TS_TOKEN_TERMINAL, word->index);
            else if (word->kind == TS_RULE_EXTERNAL) ts_tokens_insert(tokens, TS_TOKEN_EXTERNAL, word->index);
        }
    }
    tokens->eof |= source->eof;
}

void ts_lex_groups_add(TsLexGroups *groups, size_t state, const TsTokenSet *valid, const TsTokenSet *reserved,
                       const TsTokenSet *keywords, const TsRuleSymbol *word, const TsCoincidentTokens *coincident,
                       const TsTokenConflictStatus *conflicts) {
    TsLexGroup entry = {0};
    add_tokens(&entry.tokens, valid, keywords, word);
    add_tokens(&entry.tokens, reserved, keywords, word);
    for (size_t i = 0; i < groups->len; ++i) {
        TsLexGroup *group = &groups->items[i];
        if (can_merge(&group->tokens, &entry.tokens, coincident, conflicts)) {
            ts_tokens_union(&group->tokens, &entry.tokens);
            array_push(&group->parse_states, state);
            ts_tokens_free(&entry.tokens);
            return;
        }
    }
    array_push(&entry.parse_states, state);
    array_push(groups, entry);
}

void ts_lex_groups_free(TsLexGroups *groups) {
    for (size_t i = 0; i < groups->len; ++i) {
        ts_tokens_free(&groups->items[i].tokens);
        array_free(&groups->items[i].parse_states);
    }
    array_free(groups);
}
