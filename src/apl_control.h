#ifndef MEP_APL_CONTROL_H
#define MEP_APL_CONTROL_H

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct AplControlPair {
    const char *open;
    const char *close;
    bool loop;
} AplControlPair;

/** @brief Looks up an uppercase opening word without its colon. */
const AplControlPair *apl_control_pair(StrView word);
bool apl_control_is_end(StrView word);
bool apl_control_matches_end(const AplControlPair *pair, StrView word);
bool apl_control_matches_until(const AplControlPair *pair);

#ifdef __cplusplus
}
#endif
#endif
