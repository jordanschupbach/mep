#ifndef MEP_TS_GENERATE_LR_ITEMS_H
#define MEP_TS_GENERATE_LR_ITEMS_H

#include "extract_tokens.h"
#include "first_last.h"
#include "parse_state_index.h"
#include "process_inlines.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct TsLrItem {
    uint32_t variable_index, step_index;
    const TsFlatProduction *production;
    bool has_preceding_inherited_fields;
} TsLrItem;

typedef struct TsLrEntry {
    TsLrItem item;
    TsTokenSet lookaheads;
    size_t following_reserved_word_set;
} TsLrEntry;

typedef ARRAY(TsLrEntry) TsLrItemSet;
typedef struct TsLrClosure TsLrClosure;

TsLrItem ts_lr_start_item(void);
TsParseItemView ts_lr_item_view(TsLrItem item);
TsFlatStep ts_lr_read_step(const void *production, size_t index);
TsParseItemEntryView ts_lr_read_entry(const void *entries, size_t index);
const TsFlatStep *ts_lr_step(TsLrItem item);
int ts_lr_item_compare(TsLrItem left, TsLrItem right);
bool ts_lr_tokens_contain(const TsTokenSet *tokens, TsRuleSymbol symbol);
TsLrEntry *ts_lr_item_set_insert(TsLrItemSet *set, TsLrItem item);
void ts_lr_item_set_free(TsLrItemSet *set);

// The closure borrows the source grammar and inline productions.
TsLrClosure *ts_lr_closure_new(const TsFlatGrammar *flat, const TsInlineResult *inlines, const TsExtractResult *extracted);
void ts_lr_closure_free(TsLrClosure *closure);
const TsFirstLast *ts_lr_first_last(const TsLrClosure *closure, TsRuleSymbol symbol);
const TsTokenSet *ts_lr_reserved(const TsLrClosure *closure, size_t id);
// Replaces an initialized output, which may be the source set.
void ts_lr_close(const TsLrClosure *closure, const TsLrItemSet *source, TsLrItemSet *out);

#ifdef __cplusplus
}
#endif

#endif
