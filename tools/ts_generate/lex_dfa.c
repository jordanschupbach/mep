#include "lex_dfa.h"

void ts_lex_dfa_init(TsLexDfa *dfa, const TsNfa *nfa, const TsConflictToken *tokens) {
    *dfa = (TsLexDfa){.nfa = nfa, .tokens = tokens};
    strmap_init(&dfa->ids[0], sizeof(size_t));
    strmap_init(&dfa->ids[1], sizeof(size_t));
}

static void clear_states(TsLexDfaStates *states) {
    for (size_t i = 0; i < states->len; ++i) {
        TsLexDfaState *state = &states->items[i];
        for (size_t j = 0; j < state->advance.len; ++j) ts_chars_free(&state->advance.items[j].characters);
        array_free(&state->advance);
    }
    array_clear(states);
}

void ts_lex_dfa_states_free(TsLexDfaStates *states) {
    clear_states(states);
    array_free(states);
}

void ts_lex_dfa_reset(TsLexDfa *dfa) {
    clear_states(&dfa->states);
    strmap_clear(&dfa->ids[0]);
    strmap_clear(&dfa->ids[1]);
}

void ts_lex_dfa_free(TsLexDfa *dfa) {
    ts_lex_dfa_states_free(&dfa->states);
    strmap_free(&dfa->ids[0]);
    strmap_free(&dfa->ids[1]);
    array_free(&dfa->pending);
    array_free(&dfa->initial);
    array_free(&dfa->closure);
    array_free(&dfa->completions);
    ts_nfa_transitions_free(&dfa->transitions);
}

static size_t add_state(TsLexDfa *dfa, const uint32_t *ids, size_t count, bool eof) {
    ts_nfa_closure(dfa->nfa, ids, count, &dfa->closure);
    const StrView key = sv_make((const char *)dfa->closure.items, dfa->closure.len * sizeof(*dfa->closure.items));
    bool added;
    size_t *entry = strmap_put(&dfa->ids[eof], key, &added);
    if (!added) return *entry;

    const size_t index = dfa->states.len;
    *entry = index;
    TsLexDfaPending pending = {.state = index, .eof = eof};
    array_resize(&pending.closure, dfa->closure.len);
    if (pending.closure.len)
        memcpy(pending.closure.items, dfa->closure.items, pending.closure.len * sizeof(*pending.closure.items));
    array_push(&dfa->pending, pending);
    array_push(&dfa->states, ((TsLexDfaState){.eof_state = SIZE_MAX}));
    return index;
}

static bool choose_completion(TsLexDfa *dfa, const TsNfaIds *closure, TsNfaCompletion *best) {
    ts_nfa_completions(dfa->nfa, closure->items, closure->len, &dfa->completions);
    if (!dfa->completions.len) return false;
    *best = dfa->completions.items[0];
    for (size_t i = 1; i < dfa->completions.len; ++i) {
        const TsNfaCompletion candidate = dfa->completions.items[i];
        if (!ts_conflict_prefer_token(*best, dfa->tokens[best->variable].implicit_precedence,
                                      candidate, dfa->tokens[candidate.variable].implicit_precedence))
            *best = candidate;
    }
    return true;
}

static bool has_separator(const TsNfa *nfa, const TsNfaIds *closure) {
    for (size_t i = 0; i < closure->len; ++i) {
        const TsNfaState *state = &nfa->items[closure->items[i]];
        if (state->kind == TS_NFA_ADVANCE && state->separator) return true;
    }
    return false;
}

static void populate_state(TsLexDfa *dfa, const TsLexDfaPending *pending) {
    TsNfaCompletion completion = {0};
    const bool accepts = choose_completion(dfa, &pending->closure, &completion);
    const bool separator = has_separator(dfa->nfa, &pending->closure);
    ts_nfa_transitions(dfa->nfa, pending->closure.items, pending->closure.len, &dfa->transitions);
    size_t active_count = pending->closure.len;
    if (pending->eof) {
        const size_t next = add_state(dfa, NULL, 0, false);
        dfa->states.items[pending->state].eof_state = next;
        active_count = dfa->closure.len;
    }
    for (size_t i = 0; i < dfa->transitions.len; ++i) {
        TsNfaTransition *transition = &dfa->transitions.items[i];
        if (accepts) {
            const size_t token = completion.variable;
            const uint32_t first = token ? dfa->tokens[token - 1].start + 1 : 0;
            const uint32_t last = dfa->tokens[token].start;
            if (!ts_conflict_prefer_transition(transition->precedence, transition->separator, transition->states.items,
                                               transition->states.len, completion.precedence, separator, first, last))
                continue;
        }
        const size_t next = add_state(dfa, transition->states.items, transition->states.len,
                                      pending->eof && transition->separator);
        active_count = dfa->closure.len;
        const TsLexDfaAdvance advance = {transition->characters, next, !transition->separator};
        transition->characters = (TsCharSet){0};
        array_push(&dfa->states.items[pending->state].advance, advance);
    }
    TsLexDfaState *state = &dfa->states.items[pending->state];
    if (accepts) {
        state->accept = TS_LEX_DFA_TOKEN;
        state->terminal = completion.variable;
    } else if (!active_count) {
        // EOF acceptance uses the last requested closure, including a reused state.
        state->accept = TS_LEX_DFA_EOF;
    }
}

size_t ts_lex_dfa_add_tokens(TsLexDfa *dfa, const TsTokenSet *tokens) {
    array_clear(&dfa->initial);
    const TsTokenBits *terminals = &tokens->terminals;
    for (size_t i = ts_token_next_bit(terminals, 0); i != SIZE_MAX; i = ts_token_next_bit(terminals, i + 1))
        array_push(&dfa->initial, dfa->tokens[i].start);
    const bool eof = tokens->eof || tokens->end_of_extra || ts_token_next_bit(&tokens->externals, 0) != SIZE_MAX;
    const size_t root = add_state(dfa, dfa->initial.items, dfa->initial.len, eof);
    for (size_t i = 0; i < dfa->pending.len; ++i) {
        TsLexDfaPending pending = dfa->pending.items[i];
        populate_state(dfa, &pending);
        array_free(&pending.closure);
    }
    array_clear(&dfa->pending);
    return root;
}

static void add_large_set(TsLexLargeSets *sets, size_t token, const TsCharSet *characters) {
    enum { large_range_count = 8 };
    if (characters->len <= large_range_count) return;
    for (size_t i = 0; i < sets->len; ++i)
        if (ts_chars_equal(&sets->items[i].characters, characters)) return;
    TsLexLargeSet candidate = {.terminal = token};
    ts_chars_copy(&candidate.characters, characters);
    array_push(sets, candidate);
}

void ts_lex_dfa_large_sets(TsLexDfa *dfa, size_t token_count, TsLexLargeSets *out) {
    TsTokenSet only = {0};
    for (size_t token = 0; token < token_count; ++token) {
        ts_lex_dfa_reset(dfa);
        ts_tokens_insert(&only, TS_TOKEN_TERMINAL, token);
        ts_lex_dfa_add_tokens(dfa, &only);
        ts_tokens_remove(&only, TS_TOKEN_TERMINAL, token);
        for (size_t i = 0; i < dfa->states.len; ++i) {
            const TsLexDfaState *state = &dfa->states.items[i];
            TsCharSet all_main = {0};
            for (size_t j = 0; j < state->advance.len; ++j) {
                const TsLexDfaAdvance *action = &state->advance.items[j];
                if (action->in_main_token) ts_chars_add(&all_main, &action->characters);
                else add_large_set(out, SIZE_MAX, &action->characters);
            }
            add_large_set(out, token, &all_main);
            ts_chars_free(&all_main);
        }
    }
    ts_tokens_free(&only);
}

void ts_lex_large_sets_free(TsLexLargeSets *sets) {
    for (size_t i = 0; i < sets->len; ++i) ts_chars_free(&sets->items[i].characters);
    array_free(sets);
}
