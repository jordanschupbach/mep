#ifndef MEP_TS_GENERATE_IDENTIFY_KEYWORDS_H
#define MEP_TS_GENERATE_IDENTIFY_KEYWORDS_H

#include "coincident_tokens.h"
#include "token_conflicts.h"

#ifdef __cplusplus
extern "C" {
#endif

// The NFA starts and conflict matrix use the terminal order of the
// coincident index. with_word tells which parse states accept the word symbol.
// Append identified keywords to out.
void ts_identify_keywords(const TsNfa *nfa, const uint32_t *starts, size_t word,
                          const TsTokenConflictStatus *conflicts, const TsCoincidentTokens *coincident,
                          const uint8_t *with_word, TsTokenSet *out);

#ifdef __cplusplus
}
#endif

#endif
