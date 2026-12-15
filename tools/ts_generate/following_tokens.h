#ifndef MEP_TS_GENERATE_FOLLOWING_TOKENS_H
#define MEP_TS_GENERATE_FOLLOWING_TOKENS_H

#include "token_set.h"

#ifdef __cplusplus
extern "C" {
#endif

// Each row holds the terminals which can follow the corresponding terminal.
void ts_following_add_step(TsTokenSet *const *rows, const TsTokenSet *last, const TsTokenSet *first,
                           const TsTokenSet *reserved_first);
void ts_following_add_extras(TsTokenSet *const *rows, size_t count, const TsTokenSet *extras);

#ifdef __cplusplus
}
#endif

#endif
