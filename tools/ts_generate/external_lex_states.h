#ifndef MEP_TS_GENERATE_EXTERNAL_LEX_STATES_H
#define MEP_TS_GENERATE_EXTERNAL_LEX_STATES_H

#include "token_set.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct TsExternalLexStates {
    size_t *by_internal;
    ARRAY(TsTokenSet) states;
} TsExternalLexStates;

// internal_tokens is indexed by external token and uses SIZE_MAX for
// tokens with no corresponding internal terminal.
void ts_external_lex_init(TsExternalLexStates *table, size_t terminal_count, const size_t *internal_tokens,
                          size_t external_count);
void ts_external_lex_free(TsExternalLexStates *table);
size_t ts_external_lex_add_state(TsExternalLexStates *table, const TsTokenSet *tokens);

#ifdef __cplusplus
}
#endif

#endif
