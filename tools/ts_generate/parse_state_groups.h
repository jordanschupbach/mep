#ifndef MEP_TS_GENERATE_PARSE_STATE_GROUPS_H
#define MEP_TS_GENERATE_PARSE_STATE_GROUPS_H

#include "base/array.h"
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef ARRAY(size_t) TsParseStateIds;
typedef ARRAY(TsParseStateIds) TsParseStateGroups;

typedef bool (*TsParseStateSplit)(void *context, size_t left, size_t right, const size_t *groups);

// Core IDs are contiguous. The error and start states have core IDs 0 and 1.
void ts_parse_state_groups(const size_t *cores, size_t count, void *context, TsParseStateSplit conflict,
                           TsParseStateSplit successors_differ, TsParseStateGroups *groups, size_t *ids);
void ts_parse_state_groups_free(TsParseStateGroups *groups);

// The caller marks all shift and goto destinations in referenced. The output
// lists retained original states and maps them to the new order.
size_t ts_order_parse_states(const size_t *sizes, const uint8_t *referenced, size_t count, size_t *order,
                             size_t *new_ids);

#ifdef __cplusplus
}
#endif

#endif
