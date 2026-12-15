#ifndef MEP_TS_GENERATE_PARSE_ROW_LEX_H
#define MEP_TS_GENERATE_PARSE_ROW_LEX_H

#include "external_lex_states.h"
#include "lex_tables.h"
#include "minimize_parse.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct TsParseRowLexInput {
    const TsNfa *nfa;
    const TsConflictToken *tokens;
    size_t token_count;
    const TsTokenSet *keywords;
    const TsRuleSymbol *word;
    const TsCoincidentTokens *coincident;
    const TsTokenConflictStatus *conflicts;
    const size_t *internal_tokens;
    size_t external_count;
} TsParseRowLexInput;

// Replaces the initialized lexer tables and external states. Assigns lexer
// starts and flags to the minimized parse rows.
void ts_parse_rows_build_lex(TsParseRows *rows, const TsParseRowLexInput *input, TsLexTables *lex,
                             TsExternalLexStates *external);

#ifdef __cplusplus
}
#endif

#endif
