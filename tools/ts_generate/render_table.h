#ifndef MEP_TS_GENERATE_RENDER_TABLE_H
#define MEP_TS_GENERATE_RENDER_TABLE_H

#include "base/map.h"
#include "parse_compat.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct TsRenderActionList {
    const void *actions;
    size_t count;
    bool reusable;
} TsRenderActionList;

typedef TsParseActionView (*TsReadRenderAction)(const void *actions, size_t index);

typedef struct TsRenderActionEntry {
    TsRenderActionList list;
    size_t offset, next;
} TsRenderActionEntry;

typedef struct TsRenderActions {
    IntMap by_hash;
    ARRAY(TsRenderActionEntry) entries;
    size_t next_offset;
    TsReadRenderAction read;
} TsRenderActions;

void ts_render_actions_init(TsRenderActions *actions, TsReadRenderAction read);
void ts_render_actions_free(TsRenderActions *actions);
// Borrow each distinct list until the index is freed.
size_t ts_render_action_id(TsRenderActions *actions, TsRenderActionList list);

typedef struct TsRenderCell {
    TsRuleSymbol symbol;
    size_t value;
    bool is_goto;
} TsRenderCell;

typedef struct TsRenderBucket {
    size_t start, count, value;
    bool is_goto;
} TsRenderBucket;

typedef ARRAY(TsRenderBucket) TsRenderBuckets;

size_t ts_render_dense_prefix(const size_t *row_sizes, size_t count, size_t symbols);
// Sort the input cells and replace buckets. Return the number of encoded words.
size_t ts_render_small_row(TsRenderCell *cells, size_t count, TsRenderBuckets *buckets);
void ts_render_buckets_free(TsRenderBuckets *buckets);

#ifdef __cplusplus
}
#endif

#endif
