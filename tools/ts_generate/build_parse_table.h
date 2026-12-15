#ifndef MEP_TS_GENERATE_BUILD_PARSE_TABLE_H
#define MEP_TS_GENERATE_BUILD_PARSE_TABLE_H

#include "lr_items.h"
#include "normalize_input.h"
#include "parse_rows.h"
#include "production_info.h"

typedef struct TsParseTableInput {
    const TsGrammar *grammar;
    const TsExpandedVariables *variables;
    const TsExtractResult *extracted;
    const TsFlatGrammar *flat;
    const TsLrClosure *closure;
    const TsNodeSummaries *summaries;
} TsParseTableInput;

// Builds the initial LR states, in discovery order, into empty rows.
bool ts_build_parse_table(const TsParseTableInput *input, TsParseRows *rows, TsProductionInfos *productions, Str *error);

#endif
