#ifndef MEP_TS_GENERATE_NODE_SUMMARY_H
#define MEP_TS_GENERATE_NODE_SUMMARY_H

#include "base/map.h"
#include "flatten_grammar.h"
#include "node_type_json.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct TsChildQuantity {
    bool exists, required, multiple;
} TsChildQuantity;

typedef struct TsChildSummary {
    TsChildQuantity quantity;
    ARRAY(TsNodeChild) types;
} TsChildSummary;

typedef struct TsNodeSummary {
    StrMap fields;  // TsChildSummary values.
    TsChildSummary children, unfielded;
    bool has_multi_step_production;
} TsNodeSummary;

typedef ARRAY(TsNodeSummary) TsNodeSummaries;

typedef struct TsNodeSummaryInput {
    const TsFlatGrammar *grammar;
    const TsNodeSymbol *variables, *terminals, *externals;
    size_t terminal_count, external_count;
    const TsRuleSymbol *supertypes, *inlines;
    size_t supertype_count, inline_count;
} TsNodeSummaryInput;

void tsgen_node_summaries_free(TsNodeSummaries *summaries);
// On success replaces initialized output. Child-name views borrow input storage.
bool tsgen_node_summaries(const TsNodeSummaryInput *input, TsNodeSummaries *out, Str *error);
bool tsgen_render_node_summaries(const TsNodeSummaryInput *input, const TsNodeSummaries *summaries,
                                 const TsRuleSymbol *extras, size_t extra_count, TsJson *out, Str *error);

#ifdef __cplusplus
}
#endif
#endif
