#ifndef MEP_TS_GENERATE_LEX_TABLES_H
#define MEP_TS_GENERATE_LEX_TABLES_H

#include "lex_dfa.h"
#include "lex_groups.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct TsLexParseState {
    const TsTokenSet *valid, *reserved;
} TsLexParseState;

typedef struct TsLexTables {
    TsLexDfaStates main, keyword;
    TsLexLargeSets large_sets;
} TsLexTables;

void ts_lex_tables_free(TsLexTables *tables);
// Replaces initialized tables and writes one lexer start per parse state.
// Pass NULL for word if the grammar has no word symbol.
void ts_lex_tables_build(const TsNfa *nfa, const TsConflictToken *tokens, size_t token_count,
                         const TsLexParseState *states, size_t state_count, const TsTokenSet *keywords,
                         const TsRuleSymbol *word, const TsCoincidentTokens *coincident,
                         const TsTokenConflictStatus *conflicts, size_t *starts, TsLexTables *tables);

#ifdef __cplusplus
}
#endif

#endif
