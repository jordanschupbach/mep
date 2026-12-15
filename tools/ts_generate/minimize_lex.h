#ifndef MEP_TS_GENERATE_MINIMIZE_LEX_H
#define MEP_TS_GENERATE_MINIMIZE_LEX_H

#include "lex_dfa.h"

#ifdef __cplusplus
extern "C" {
#endif

// Finalizes the DFA state table and fills one new ID per original state.
// Reset the builder before adding more starts.
void ts_lex_dfa_minimize(TsLexDfa *dfa, size_t *new_ids);

#ifdef __cplusplus
}
#endif

#endif
