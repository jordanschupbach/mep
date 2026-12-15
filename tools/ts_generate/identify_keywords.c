#include "identify_keywords.h"

#include "base/mem.h"
#include "regex_unicode.h"

static bool has_alphabetical_start(const TsNfa *nfa, const TsNfaIds *closure) {
    for (size_t i = 0; i < closure->len; ++i) {
        const TsNfaState *state = &nfa->items[closure->items[i]];
        if (state->kind != TS_NFA_ADVANCE || state->separator) continue;
        for (size_t j = 0; j < state->characters.len; ++j) {
            const TsCharRange range = state->characters.items[j];
            for (uint32_t c = range.start; c < range.end; ++c) {
                if (c >= 0xD800 && c <= 0xDFFF) continue;
                if (c != '_' && !ts_regex_is_alphabetic(c)) return false;
            }
        }
    }
    return true;
}

static bool has_preferred_candidate(size_t token, const bool *candidates, size_t count,
                                    const TsTokenConflictStatus *conflicts) {
    for (size_t other = 0; other < count; ++other)
        if (other != token && candidates[other] && conflicts[other * count + token].matches_same_string) return true;
    return false;
}

static bool has_state_without_word(const TsCoincidentStates *states, const uint8_t *with_word) {
    for (size_t i = 0; i < states->len; ++i)
        if (!with_word[states->items[i]]) return true;
    return false;
}

static bool all_conflicts_match_word(size_t token, size_t word, const bool *candidates,
                                     const TsTokenConflictStatus *conflicts, const TsCoincidentTokens *coincident,
                                     const uint8_t *with_word) {
    const size_t count = coincident->token_count;
    for (size_t other = 0; other < count; ++other) {
        if (candidates[other]) continue;
        if (ts_conflict_status_equal(conflicts[token * count + other], conflicts[word * count + other])) continue;
        if (has_state_without_word(ts_coincident_states(coincident, token, other), with_word)) return false;
    }
    return true;
}

void ts_identify_keywords(const TsNfa *nfa, const uint32_t *starts, size_t word,
                          const TsTokenConflictStatus *conflicts, const TsCoincidentTokens *coincident,
                          const uint8_t *with_word, TsTokenSet *out) {
    const size_t count = coincident->token_count;
    bool *candidates = xcalloc(count, sizeof(*candidates));
    TsNfaIds closure = ARRAY_INIT;
    for (size_t token = 0; token < count; ++token) {
        const TsTokenConflictStatus status = conflicts[token * count + word];
        if (!status.matches_same_string || status.matches_different_string) continue;
        ts_nfa_closure(nfa, &starts[token], 1, &closure);
        candidates[token] = has_alphabetical_start(nfa, &closure);
    }
    array_free(&closure);

    for (size_t token = 0; token < count; ++token) {
        if (candidates[token] &&
            !has_preferred_candidate(token, candidates, count, conflicts) &&
            all_conflicts_match_word(token, word, candidates, conflicts, coincident, with_word))
            ts_tokens_insert(out, TS_TOKEN_TERMINAL, token);
    }
    free(candidates);
}
