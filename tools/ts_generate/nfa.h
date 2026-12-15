#ifndef MEP_TS_GENERATE_NFA_H
#define MEP_TS_GENERATE_NFA_H

#include "character_set.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum TsNfaKind { TS_NFA_ADVANCE, TS_NFA_SPLIT, TS_NFA_ACCEPT } TsNfaKind;

typedef struct TsNfaState {
    TsNfaKind kind;
    TsCharSet characters;
    uint32_t next, right;
    bool separator;
    int32_t precedence;
    size_t variable_index;
} TsNfaState;

typedef ARRAY(TsNfaState) TsNfa;

void ts_nfa_free(TsNfa *nfa);
void ts_nfa_copy(TsNfa *out, const TsNfa *nfa);
void ts_nfa_pop(TsNfa *nfa);
void ts_nfa_push_accept(TsNfa *nfa, size_t variable, int32_t precedence);
void ts_nfa_push_split(TsNfa *nfa, uint32_t left, uint32_t right);
void ts_nfa_set_split(TsNfa *nfa, uint32_t id, uint32_t left, uint32_t right);
// Takes ownership of the ranges and resets characters to an empty set.
void ts_nfa_push_advance(TsNfa *nfa, TsCharSet *characters, uint32_t next, bool separator, int32_t precedence);

typedef ARRAY(uint32_t) TsNfaIds;

typedef struct TsNfaTransition {
    TsCharSet characters;
    TsNfaIds states;
    bool separator;
    int32_t precedence;
} TsNfaTransition;

typedef ARRAY(TsNfaTransition) TsNfaTransitions;

typedef struct TsNfaCompletion {
    size_t variable;
    int32_t precedence;
} TsNfaCompletion;

typedef ARRAY(TsNfaCompletion) TsNfaCompletions;

// Use initialized output arrays. Each function replaces its output.
// State IDs and split targets refer to the supplied NFA.
void ts_nfa_closure(const TsNfa *nfa, const uint32_t *ids, size_t count, TsNfaIds *out);
void ts_nfa_transitions(const TsNfa *nfa, const uint32_t *ids, size_t count, TsNfaTransitions *out);
void ts_nfa_completions(const TsNfa *nfa, const uint32_t *ids, size_t count, TsNfaCompletions *out);
void ts_nfa_transitions_free(TsNfaTransitions *transitions);

#ifdef __cplusplus
}
#endif
#endif
