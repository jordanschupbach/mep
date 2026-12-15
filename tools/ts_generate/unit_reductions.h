#ifndef MEP_TS_GENERATE_UNIT_REDUCTIONS_H
#define MEP_TS_GENERATE_UNIT_REDUCTIONS_H

#include "parse_compat.h"

#ifdef __cplusplus
extern "C" {
#endif

// Returns the eligible nonterminal reduced by this state, or SIZE_MAX.
size_t ts_parse_unit_symbol(const TsParseStateView *state, const uint8_t *eligible, size_t symbol_count);

// Resolves a referenced state through the originating state's original gotos.
// Missing gotos, extra shifts, and cycles leave the original target in place.
size_t ts_parse_follow_units(const TsParseStateView *source, const size_t *units, size_t count, size_t target);

#ifdef __cplusplus
}
#endif

#endif
