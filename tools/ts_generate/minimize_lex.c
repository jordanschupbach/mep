#include "minimize_lex.h"

#include "base/mem.h"
#include "base/sort.h"

typedef ARRAY(size_t) StateIds;
typedef ARRAY(StateIds) Groups;

static int compare_size(size_t a, size_t b) { return (a > b) - (a < b); }

static int compare_accept(const TsLexDfaState *a, const TsLexDfaState *b) {
    // The generator orders no acceptance, EOF, and then terminal IDs.
    const unsigned left = a->accept == TS_LEX_DFA_TOKEN ? 2 : a->accept == TS_LEX_DFA_EOF;
    const unsigned right = b->accept == TS_LEX_DFA_TOKEN ? 2 : b->accept == TS_LEX_DFA_EOF;
    if (left != right) return compare_size(left, right);
    return left == 2 ? compare_size(a->terminal, b->terminal) : 0;
}

static int compare_states(const TsLexDfaState *a, const TsLexDfaState *b, bool compare_targets) {
    int order = compare_accept(a, b);
    if (order) return order;
    const bool left_eof = a->eof_state != SIZE_MAX, right_eof = b->eof_state != SIZE_MAX;
    if (left_eof != right_eof) return compare_size(left_eof, right_eof);
    if (left_eof && compare_targets && a->eof_state != b->eof_state)
        return compare_size(a->eof_state, b->eof_state);

    const size_t count = a->advance.len < b->advance.len ? a->advance.len : b->advance.len;
    for (size_t i = 0; i < count; ++i) {
        const TsLexDfaAdvance *left = &a->advance.items[i], *right = &b->advance.items[i];
        order = ts_chars_compare(&left->characters, &right->characters);
        if (order) return order;
        if (compare_targets && left->state != right->state) return compare_size(left->state, right->state);
        if (left->in_main_token != right->in_main_token)
            return compare_size(left->in_main_token, right->in_main_token);
    }
    return compare_size(a->advance.len, b->advance.len);
}

static int compare_signature(const void *a, const void *b, void *context) {
    const size_t left = *(const size_t *)a, right = *(const size_t *)b;
    if (!left || !right) return compare_size(left, right);
    const TsLexDfaState *states = context;
    return compare_states(&states[left], &states[right], false);
}

static int compare_first_id(const void *a, const void *b, void *context) {
    (void)context;
    return compare_size(((const StateIds *)a)->items[0], ((const StateIds *)b)->items[0]);
}

static void initial_groups(TsLexDfa *dfa, Groups *groups) {
    StateIds sorted = ARRAY_INIT;
    for (size_t i = 0; i < dfa->states.len; ++i) array_push(&sorted, i);
    sort_stable(sorted.items, sorted.len, sizeof(*sorted.items), compare_signature, dfa->states.items);
    for (size_t start = 0; start < sorted.len;) {
        StateIds group = ARRAY_INIT;
        size_t end = start;
        do {
            array_push(&group, sorted.items[end++]);
        } while (end < sorted.len && !compare_signature(&sorted.items[start], &sorted.items[end], dfa->states.items));
        array_push(groups, group);
        start = end;
    }
    array_free(&sorted);
    // Each group is already ordered by original state ID.
    sort_stable(groups->items, groups->len, sizeof(*groups->items), compare_first_id, NULL);
}

static bool different_targets(const TsLexDfaState *a, const TsLexDfaState *b, const size_t *ids) {
    // Equal signatures guarantee equal transition counts. EOF destinations are
    // excluded from refinement, as in the original lexer minimizer.
    for (size_t i = 0; i < a->advance.len; ++i)
        if (ids[a->advance.items[i].state] != ids[b->advance.items[i].state]) return true;
    return false;
}

static bool split_groups(const TsLexDfaState *states, Groups *groups, size_t *ids) {
    bool changed = false;
    for (size_t g = 1; g < groups->len; ++g) {
        StateIds *group = &groups->items[g];
        const TsLexDfaState *first = &states[group->items[0]];
        StateIds moved = ARRAY_INIT;
        size_t kept = 1;
        for (size_t i = 1; i < group->len; ++i) {
            const size_t state = group->items[i];
            if (different_targets(first, &states[state], ids)) array_push(&moved, state);
            else group->items[kept++] = state;
        }
        if (!moved.len) continue;
        group->len = kept;
        for (size_t i = 0; i < moved.len; ++i) ids[moved.items[i]] = groups->len;
        array_push(groups, moved);
        changed = true;
    }
    return changed;
}

static int compare_final(const void *a, const void *b, void *context) {
    const TsLexDfaState *states = context;
    return compare_states(&states[*(const size_t *)a], &states[*(const size_t *)b], true);
}

void ts_lex_dfa_minimize(TsLexDfa *dfa, size_t *new_ids) {
    if (!dfa->states.len) return;
    Groups groups = ARRAY_INIT;
    initial_groups(dfa, &groups);
    for (size_t g = 0; g < groups.len; ++g)
        for (size_t i = 0; i < groups.items[g].len; ++i) new_ids[groups.items[g].items[i]] = g;
    while (split_groups(dfa->states.items, &groups, new_ids)) {
    }

    TsLexDfaState *states = xcalloc(groups.len, sizeof(*states));
    StateIds sorted = ARRAY_INIT;
    for (size_t g = 0; g < groups.len; ++g) {
        StateIds *group = &groups.items[g];
        states[g] = dfa->states.items[group->items[0]];
        for (size_t k = 1; k < group->len; ++k) {
            TsLexDfaState *unused = &dfa->states.items[group->items[k]];
            for (size_t i = 0; i < unused->advance.len; ++i) ts_chars_free(&unused->advance.items[i].characters);
            array_free(&unused->advance);
        }
        for (size_t i = 0; i < states[g].advance.len; ++i)
            states[g].advance.items[i].state = new_ids[states[g].advance.items[i].state];
        if (states[g].eof_state != SIZE_MAX) states[g].eof_state = new_ids[states[g].eof_state];
        array_free(group);
        array_push(&sorted, g);
    }

    sort_stable(sorted.items + 1, sorted.len - 1, sizeof(*sorted.items), compare_final, states);
    size_t *order = xcalloc(groups.len, sizeof(*order));
    for (size_t i = 0; i < groups.len; ++i) order[sorted.items[i]] = i;
    for (size_t i = 0; i < dfa->states.len; ++i) new_ids[i] = order[new_ids[i]];
    for (size_t i = 0; i < groups.len; ++i) {
        TsLexDfaState state = states[sorted.items[i]];
        for (size_t j = 0; j < state.advance.len; ++j) state.advance.items[j].state = order[state.advance.items[j].state];
        if (state.eof_state != SIZE_MAX) state.eof_state = order[state.eof_state];
        dfa->states.items[i] = state;
    }
    dfa->states.len = groups.len;
    free(order);
    free(states);
    array_free(&sorted);
    array_free(&groups);
}
