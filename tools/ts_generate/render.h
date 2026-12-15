#ifndef MEP_TS_GENERATE_RENDER_H
#define MEP_TS_GENERATE_RENDER_H

#include "normalize_input.h"
#include "parse_row_lex.h"
#include "pipeline.h"
#include "production_info.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct TsRenderInput {
    StrView name;
    const TsRuleSymbol *symbols;
    size_t symbol_count;
    const TsExtractResult *extracted;
    const TsExpandedVariables *variables;
    const TsDefaultAliases *aliases;
    const TsFlatGrammar *flat;
    const TsNodeSummaries *summaries;
    const TsProductionInfos *productions;
    const TsParseRows *rows;
    const TsLexTables *lex;
    const TsExternalLexStates *external;
    size_t abi;
    const TsGenVersion *version;
} TsRenderInput;

// On success replaces the initialized parser output.
bool ts_render_c(const TsRenderInput *input, Str *parser, Str *error);

#ifdef __cplusplus
}
#endif

#endif
