#ifndef MEP_TS_GENERATE_LEX_DFA_H
#define MEP_TS_GENERATE_LEX_DFA_H

#include "base/map.h"
#include "token_conflicts.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum TsLexDfaAccept { TS_LEX_DFA_NO_ACCEPT, TS_LEX_DFA_TOKEN, TS_LEX_DFA_EOF } TsLexDfaAccept;

typedef struct TsLexDfaAdvance {
    TsCharSet characters;
    size_t state;
    bool in_main_token;
} TsLexDfaAdvance;

typedef struct TsLexDfaState {
    TsLexDfaAccept accept;
    size_t terminal, eof_state; // SIZE_MAX for no EOF transition
    ARRAY(TsLexDfaAdvance) advance;
} TsLexDfaState;

typedef struct TsLexDfaPending {
    size_t state;
    TsNfaIds closure;
    bool eof;
} TsLexDfaPending;

typedef ARRAY(TsLexDfaState) TsLexDfaStates;

typedef struct TsLexDfa {
    TsLexDfaStates states;
    const TsNfa *nfa;
    const TsConflictToken *tokens;
    StrMap ids[2];
    ARRAY(TsLexDfaPending) pending;
    TsNfaIds initial, closure;
    TsNfaCompletions completions;
    TsNfaTransitions transitions;
} TsLexDfa;

typedef struct TsLexLargeSet {
    size_t terminal; // SIZE_MAX for separator transitions
    TsCharSet characters;
} TsLexLargeSet;

typedef ARRAY(TsLexLargeSet) TsLexLargeSets;

// Tokens are indexed by terminal and in ascending NFA start-state order.
void ts_lex_dfa_init(TsLexDfa *dfa, const TsNfa *nfa, const TsConflictToken *tokens);
void ts_lex_dfa_reset(TsLexDfa *dfa);
void ts_lex_dfa_free(TsLexDfa *dfa);
void ts_lex_dfa_states_free(TsLexDfaStates *states);
size_t ts_lex_dfa_add_tokens(TsLexDfa *dfa, const TsTokenSet *tokens);

// Reuses the DFA builder for one terminal at a time, resetting its previous state graph.
void ts_lex_dfa_large_sets(TsLexDfa *dfa, size_t token_count, TsLexLargeSets *out);
void ts_lex_large_sets_free(TsLexLargeSets *sets);

#ifdef __cplusplus
}
#endif

#endif
