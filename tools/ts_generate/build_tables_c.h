#ifndef MEP_TS_GENERATE_BUILD_TABLES_C_H
#define MEP_TS_GENERATE_BUILD_TABLES_C_H

#include "normalize_input.h"
#include "parse_row_lex.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct TsFollowingSets {
    const TsTokenSet *last, *first, *reserved;
} TsFollowingSets;

typedef TsFollowingSets (*TsReadFollowingSets)(const void *context, TsRuleSymbol left, TsRuleSymbol right);

typedef struct TsBuildTablesInput {
    const TsExtractResult *extracted;
    const TsExpandedVariables *variables;
    const TsExpandedLexical *lexical;
    const TsDefaultAliases *aliases;
    const TsFlatGrammar *flat;
    const TsInlineResult *inlines;
    const void *following_context;
    TsReadFollowingSets read_following;
} TsBuildTablesInput;

// Finalizes the initial LR rows (error state first, then start state) and
// replaces the initialized table outputs.
void ts_build_tables(const TsBuildTablesInput *input, TsParseRows *rows, TsExtractSymbols *symbols,
                     TsLexTables *lex, TsExternalLexStates *external);

#ifdef __cplusplus
}
#endif

#endif
