#ifndef MEP_TS_GENERATE_COINCIDENT_TOKENS_H
#define MEP_TS_GENERATE_COINCIDENT_TOKENS_H

#include "token_set.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef ARRAY(size_t) TsCoincidentStates;

typedef struct TsCoincidentTokens {
    size_t token_count;
    TsCoincidentStates *entries;
} TsCoincidentTokens;

void ts_coincident_init(TsCoincidentTokens *index, size_t token_count);
void ts_coincident_free(TsCoincidentTokens *index);
// Add each parse state once, in increasing state order.
void ts_coincident_add_state(TsCoincidentTokens *index, size_t state, const TsTokenSet *tokens);
const TsCoincidentStates *ts_coincident_states(const TsCoincidentTokens *index, size_t a, size_t b);

#ifdef __cplusplus
}
#endif

#endif
