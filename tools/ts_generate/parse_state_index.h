#ifndef MEP_TS_GENERATE_PARSE_STATE_INDEX_H
#define MEP_TS_GENERATE_PARSE_STATE_INDEX_H

#include "base/map.h"
#include "parse_item.h"
#include "token_set.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct TsParseItemSetView {
    const void *entries;
    size_t count;
} TsParseItemSetView;

typedef struct TsParseItemEntryView {
    TsParseItemView item;
    const TsTokenSet *lookaheads;
    size_t reserved;
} TsParseItemEntryView;

typedef TsParseItemEntryView (*TsReadParseItemEntry)(const void *entries, size_t index);

typedef struct TsIndexedParseState {
    TsParseItemSetView set;
    size_t core, next_state, next_core;
} TsIndexedParseState;

typedef struct TsParseStateIndex {
    IntMap states_by_hash, cores_by_hash;
    ARRAY(TsIndexedParseState) states;
    size_t core_count;
    TsReadParseItemEntry read_entry;
    TsReadParseStep read_step;
    TsParseItemStringHash hash_text;
} TsParseStateIndex;

void ts_parse_state_index_init(TsParseStateIndex *index, TsReadParseItemEntry read_entry,
                               TsReadParseStep read_step, TsParseItemStringHash hash_text);
void ts_parse_state_index_free(TsParseStateIndex *index);

// An added set's entries and their lookaheads must remain valid and
// unchanged until the index is freed. State and core IDs are assigned
// independently in first-seen order.
size_t ts_parse_state_intern(TsParseStateIndex *index, TsParseItemSetView set, size_t *core, bool *added);

#ifdef __cplusplus
}
#endif

#endif
