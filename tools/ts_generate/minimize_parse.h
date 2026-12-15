#ifndef MEP_TS_GENERATE_MINIMIZE_PARSE_H
#define MEP_TS_GENERATE_MINIMIZE_PARSE_H

#include "parse_rows.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct TsParseMinimizeInput {
    const TsTokenSet *keywords, *external_partners;
    const TsTokenConflictStatus *conflicts;
    size_t token_count;
    const TsRuleSymbol *word;
    const uint8_t *unit_eligible;
    size_t nonterminal_count;
} TsParseMinimizeInput;

// Takes ownership of rows' storage and replaces it with the minimized table.
void ts_minimize_parse(TsParseRows *rows, const TsParseMinimizeInput *input);

#ifdef __cplusplus
}
#endif

#endif
