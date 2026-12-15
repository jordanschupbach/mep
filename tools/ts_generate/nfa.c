#include "nfa.h"

void ts_nfa_free(TsNfa *nfa) {
    while (nfa->len) ts_nfa_pop(nfa);
    array_free(nfa);
}

void ts_nfa_copy(TsNfa *out, const TsNfa *nfa) {
    if (out == nfa) return;
    TsNfa copy = ARRAY_INIT;
    array_resize(&copy, nfa->len);
    for (size_t i = 0; i < nfa->len; ++i) {
        copy.items[i] = nfa->items[i];
        copy.items[i].characters = (TsCharSet)ARRAY_INIT;
        ts_chars_copy(&copy.items[i].characters, &nfa->items[i].characters);
    }
    ts_nfa_free(out);
    *out = copy;
}

void ts_nfa_pop(TsNfa *nfa) {
    --nfa->len;
    ts_chars_free(&nfa->items[nfa->len].characters);
}

void ts_nfa_push_accept(TsNfa *nfa, size_t variable, int32_t precedence) {
    array_push(nfa, ((TsNfaState){.kind = TS_NFA_ACCEPT, .variable_index = variable, .precedence = precedence}));
}

void ts_nfa_push_split(TsNfa *nfa, uint32_t left, uint32_t right) {
    array_push(nfa, ((TsNfaState){.kind = TS_NFA_SPLIT, .next = left, .right = right}));
}

void ts_nfa_set_split(TsNfa *nfa, uint32_t id, uint32_t left, uint32_t right) {
    TsNfaState *state = &nfa->items[id];
    ts_chars_free(&state->characters);
    *state = (TsNfaState){.kind = TS_NFA_SPLIT, .next = left, .right = right};
}

void ts_nfa_push_advance(TsNfa *nfa, TsCharSet *characters, uint32_t next, bool separator, int32_t precedence) {
    TsNfaState state = {
        .kind = TS_NFA_ADVANCE, .characters = *characters, .next = next,
        .separator = separator, .precedence = precedence,
    };
    array_push(nfa, state);
    *characters = (TsCharSet)ARRAY_INIT;
}


static void insert_id(TsNfaIds *ids, uint32_t id) {
    size_t lo = 0, hi = ids->len;
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2;
        if (ids->items[mid] < id) lo = mid + 1;
        else hi = mid;
    }
    if (lo == ids->len || ids->items[lo] != id) array_insert(ids, lo, id);
}

static void copy_ids(TsNfaIds *out, const uint32_t *ids, size_t len) {
    array_resize(out, len);
    if (len) memcpy(out->items, ids, len * sizeof(*ids));
}

void ts_nfa_closure(const TsNfa *nfa, const uint32_t *ids, size_t count, TsNfaIds *out) {
    TsNfaIds pending = ARRAY_INIT;
    copy_ids(&pending, ids, count);
    array_clear(out);
    for (size_t i = 0; i < pending.len; ++i) {
        const uint32_t id = pending.items[i];
        const TsNfaState *state = &nfa->items[id];
        if (state->kind != TS_NFA_SPLIT) {
            insert_id(out, id);
            continue;
        }
        bool has_left = false, has_right = false;
        for (size_t j = 0; j < pending.len && !(has_left && has_right); ++j) {
            has_left |= pending.items[j] == state->next;
            has_right |= pending.items[j] == state->right;
        }
        if (!has_left) array_push(&pending, state->next);
        if (!has_right) array_push(&pending, state->right);
    }
    array_free(&pending);
}

static void transition_free(TsNfaTransition *transition) {
    ts_chars_free(&transition->characters);
    array_free(&transition->states);
}

void ts_nfa_transitions_free(TsNfaTransitions *transitions) {
    for (size_t i = 0; i < transitions->len; ++i) transition_free(&transitions->items[i]);
    array_free(transitions);
}

static void add_transitions(TsNfaTransitions *out, const TsNfaState *state) {
    TsCharSet remaining = ARRAY_INIT;
    ts_chars_copy(&remaining, &state->characters);
    for (size_t i = 0; i < out->len && remaining.len; ++i) {
        TsNfaTransition overlap = {0};
        TsNfaTransition *previous = &out->items[i];
        ts_chars_remove_intersection(&previous->characters, &remaining, &overlap.characters);
        if (!overlap.characters.len) {
            transition_free(&overlap);
            continue;
        }
        overlap.separator = previous->separator && state->separator;
        overlap.precedence = previous->precedence > state->precedence ? previous->precedence : state->precedence;
        copy_ids(&overlap.states, previous->states.items, previous->states.len);
        insert_id(&overlap.states, state->next);
        if (previous->characters.len) {
            array_insert(out, i, overlap);
            ++i;
        } else {
            transition_free(previous);
            *previous = overlap;
        }
    }
    if (remaining.len) {
        TsNfaTransition tail = {.characters = remaining, .separator = state->separator, .precedence = state->precedence};
        array_push(&tail.states, state->next);
        array_push(out, tail);
    } else {
        ts_chars_free(&remaining);
    }
}

static bool same_destination(const TsNfaTransition *left, const TsNfaTransition *right) {
    if (left->separator != right->separator || left->precedence != right->precedence ||
        left->states.len != right->states.len) return false;
    return left->states.len == 0 ||
           memcmp(left->states.items, right->states.items, left->states.len * sizeof(uint32_t)) == 0;
}

static int compare_transitions(const void *left, const void *right) {
    const TsNfaTransition *a = left, *b = right;
    return ts_chars_compare(&a->characters, &b->characters);
}

void ts_nfa_transitions(const TsNfa *nfa, const uint32_t *ids, size_t count, TsNfaTransitions *out) {
    for (size_t i = 0; i < out->len; ++i) transition_free(&out->items[i]);
    array_clear(out);
    for (size_t i = 0; i < count; ++i) {
        const TsNfaState *state = &nfa->items[ids[i]];
        if (state->kind == TS_NFA_ADVANCE) add_transitions(out, state);
    }
    for (size_t i = 0; i < out->len;) {
        size_t match = 0;
        while (match < i && !same_destination(&out->items[match], &out->items[i])) ++match;
        if (match == i) {
            ++i;
        } else {
            ts_chars_add(&out->items[match].characters, &out->items[i].characters);
            transition_free(&out->items[i]);
            array_remove(out, i);
        }
    }
    // The sets are disjoint and nonempty, so their ordering has no ties.
    if (out->len > 1) qsort(out->items, out->len, sizeof(*out->items), compare_transitions);
}

void ts_nfa_completions(const TsNfa *nfa, const uint32_t *ids, size_t count, TsNfaCompletions *out) {
    array_clear(out);
    for (size_t i = 0; i < count; ++i) {
        const TsNfaState *state = &nfa->items[ids[i]];
        if (state->kind == TS_NFA_ACCEPT)
            array_push(out, ((TsNfaCompletion){state->variable_index, state->precedence}));
    }
}
