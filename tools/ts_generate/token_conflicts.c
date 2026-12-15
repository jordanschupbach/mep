#include "token_conflicts.h"

#include "base/map.h"
#include "base/mem.h"

typedef ARRAY(TsNfaIds) StateSets;

typedef struct Analysis {
    const TsNfa *nfa;
    const TsConflictToken *tokens;
    size_t count;
    TsCharSet *following;
    TsNfaIds closure;
    TsNfaCompletions completions;
    TsNfaTransitions transitions;
} Analysis;

bool ts_conflict_status_equal(TsTokenConflictStatus a, TsTokenConflictStatus b) {
    return a.matches_prefix == b.matches_prefix && a.does_match_continuation == b.does_match_continuation &&
        a.does_match_valid_continuation == b.does_match_valid_continuation &&
        a.does_match_separators == b.does_match_separators && a.matches_same_string == b.matches_same_string &&
        a.matches_different_string == b.matches_different_string;
}

bool ts_conflict_prefer_token(TsNfaCompletion left, int32_t left_implicit,
                              TsNfaCompletion right, int32_t right_implicit) {
    if (left.precedence != right.precedence) return left.precedence > right.precedence;
    if (left_implicit != right_implicit) return left_implicit > right_implicit;
    return left.variable < right.variable;
}

bool ts_conflict_prefer_transition(int32_t precedence, bool separator, const uint32_t *states, size_t count,
                                   int32_t completed_precedence, bool has_separator, uint32_t first, uint32_t last) {
    if (precedence != completed_precedence) return precedence > completed_precedence;
    if (separator) return false;
    if (!has_separator) return true;
    for (size_t i = 0; i < count; ++i)
        if (states[i] >= first && states[i] <= last) return true;
    return false;
}

static size_t variable_for(const Analysis *analysis, uint32_t state) {
    size_t lo = 0, hi = analysis->count;
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2;
        if (analysis->tokens[mid].start < state) lo = mid + 1;
        else hi = mid;
    }
    return lo;
}

static bool has_separator(const Analysis *analysis) {
    for (size_t i = 0; i < analysis->closure.len; ++i) {
        const TsNfaState *state = &analysis->nfa->items[analysis->closure.items[i]];
        if (state->kind == TS_NFA_ADVANCE && state->separator) return true;
    }
    return false;
}

static void build_following(Analysis *analysis, const TsTokenSet *const *sets) {
    TsCharSet *starts = xcalloc(analysis->count, sizeof(*starts));
    for (size_t i = 0; i < analysis->count; ++i) {
        ts_nfa_closure(analysis->nfa, &analysis->tokens[i].start, 1, &analysis->closure);
        for (size_t j = 0; j < analysis->closure.len; ++j) {
            const TsNfaState *state = &analysis->nfa->items[analysis->closure.items[j]];
            if (state->kind == TS_NFA_ADVANCE) ts_chars_add(&starts[i], &state->characters);
        }
    }
    for (size_t i = 0; i < analysis->count; ++i) {
        const TsTokenBits *bits = &sets[i]->terminals;
        for (size_t t = ts_token_next_bit(bits, 0); t != SIZE_MAX; t = ts_token_next_bit(bits, t + 1))
            ts_chars_add(&analysis->following[i], &starts[t]);
    }
    for (size_t i = 0; i < analysis->count; ++i) ts_chars_free(&starts[i]);
    free(starts);
}

typedef struct Pair {
    size_t first, second;
    TsTokenConflictStatus *forward, *reverse;
} Pair;

static TsTokenConflictStatus *status_for(Pair pair, size_t id) { return id == pair.first ? pair.forward : pair.reverse; }

static bool complete(Analysis *analysis, Pair pair, bool separator, TsNfaCompletion *winner) {
    ts_nfa_completions(analysis->nfa, analysis->closure.items, analysis->closure.len, &analysis->completions);
    bool present = false;
    for (size_t i = 0; i < analysis->completions.len; ++i) {
        const TsNfaCompletion current = analysis->completions.items[i];
        if (separator) status_for(pair, current.variable)->does_match_separators = true;
        if (!present) {
            *winner = current;
            present = true;
        } else if (winner->variable != current.variable) {
            if (!ts_conflict_prefer_token(*winner, analysis->tokens[winner->variable].implicit_precedence, current,
                                          analysis->tokens[current.variable].implicit_precedence)) *winner = current;
            status_for(pair, winner->variable)->matches_same_string = true;
        }
    }
    return present;
}

static void record_transition(const Analysis *analysis, Pair pair, const TsNfaTransition *transition,
                              TsNfaCompletion winner, bool separator) {
    size_t advance = SIZE_MAX;
    for (size_t i = 0; i < transition->states.len; ++i) {
        advance = variable_for(analysis, transition->states.items[i]);
        if (advance == winner.variable) return;
    }
    if (advance == SIZE_MAX) return;

    const uint32_t first = winner.variable ? analysis->tokens[winner.variable - 1].start + 1 : 0;
    const uint32_t last = analysis->tokens[winner.variable].start;
    if (ts_conflict_prefer_transition(transition->precedence, transition->separator, transition->states.items,
                                      transition->states.len, winner.precedence, separator, first, last)) {
        TsTokenConflictStatus *status = status_for(pair, advance);
        const size_t other = advance == pair.first ? pair.second : pair.first;
        status->does_match_continuation = true;
        if (ts_chars_intersects(&transition->characters, &analysis->following[other]))
            status->does_match_valid_continuation = true;
    } else {
        status_for(pair, winner.variable)->matches_prefix = true;
    }
}

static bool single_variable(const Analysis *analysis, const TsNfaIds *states, size_t *variable) {
    if (!states->len) return false;
    *variable = variable_for(analysis, states->items[0]);
    for (size_t i = 1; i < states->len; ++i)
        if (variable_for(analysis, states->items[i]) != *variable) return false;
    return true;
}

static void analyze_pair(Analysis *analysis, Pair pair) {
    StrMap visited;
    strmap_init(&visited, sizeof(bool));
    StateSets queue = ARRAY_INIT;
    TsNfaIds initial = ARRAY_INIT;
    array_push(&initial, analysis->tokens[pair.first].start);
    array_push(&initial, analysis->tokens[pair.second].start);
    array_push(&queue, initial);
    while (queue.len) {
        TsNfaIds states = array_pop(&queue);
        size_t variable;
        if (single_variable(analysis, &states, &variable)) {
            status_for(pair, variable)->matches_different_string = true;
            array_free(&states);
            continue;
        }
        ts_nfa_closure(analysis->nfa, states.items, states.len, &analysis->closure);
        array_free(&states);
        const bool separator = has_separator(analysis);
        TsNfaCompletion winner = {0};
        const bool completed = complete(analysis, pair, separator, &winner);
        ts_nfa_transitions(analysis->nfa, analysis->closure.items, analysis->closure.len, &analysis->transitions);
        for (size_t i = 0; i < analysis->transitions.len; ++i) {
            TsNfaTransition *transition = &analysis->transitions.items[i];
            if (completed) record_transition(analysis, pair, transition, winner, separator);
            bool added;
            const TsNfaIds *ids = &transition->states;
            strmap_put(&visited, sv_make((const char *)ids->items, ids->len * sizeof(*ids->items)), &added);
            if (added) {
                array_push(&queue, transition->states);
                transition->states = (TsNfaIds)ARRAY_INIT;
            }
        }
    }
    array_free(&queue);
    strmap_free(&visited);
}

void ts_conflict_build(const TsNfa *nfa, const TsConflictToken *tokens, const TsTokenSet *const *following,
                       size_t count, TsTokenConflictStatus *out) {
    if (!count) return;
    memset(out, 0, xmul(xmul(count, count), sizeof(*out)));
    Analysis analysis = {.nfa = nfa, .tokens = tokens, .count = count, .following = xcalloc(count, sizeof(TsCharSet))};
    build_following(&analysis, following);
    for (size_t i = 0; i < count; ++i)
        for (size_t j = 0; j < i; ++j) analyze_pair(&analysis, (Pair){i, j, &out[count * i + j], &out[count * j + i]});
    for (size_t i = 0; i < count; ++i) ts_chars_free(&analysis.following[i]);
    free(analysis.following);
    array_free(&analysis.closure);
    array_free(&analysis.completions);
    ts_nfa_transitions_free(&analysis.transitions);
}
