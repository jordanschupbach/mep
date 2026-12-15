#ifndef MEP_TS_GENERATE_PARSE_ITEM_H
#define MEP_TS_GENERATE_PARSE_ITEM_H

#include "flatten_grammar.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct TsParseItemView {
    size_t variable, step, step_count;
    int32_t dynamic_precedence;
    bool inherited_fields;
    const void *production;
} TsParseItemView;

typedef TsFlatStep (*TsReadParseStep)(const void *production, size_t index);
typedef size_t (*TsParseItemStringHash)(StrView value);

int ts_parse_item_compare(TsParseItemView left, TsParseItemView right, TsReadParseStep read);
bool ts_parse_item_equal(TsParseItemView left, TsParseItemView right, TsReadParseStep read);
size_t ts_parse_item_hash(TsParseItemView item, TsReadParseStep read, TsParseItemStringHash hash_text);

#ifdef __cplusplus
}
#endif

#endif
