#ifndef MEP_TS_GENERATE_LEX_GROUPS_H
#define MEP_TS_GENERATE_LEX_GROUPS_H

#include "coincident_tokens.h"
#include "rule_view.h"
#include "token_conflicts.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct TsLexGroup {
    TsTokenSet tokens;
    ARRAY(size_t) parse_states;
} TsLexGroup;

typedef ARRAY(TsLexGroup) TsLexGroups;

void ts_lex_groups_free(TsLexGroups *groups);
// Pass NULL for word when the grammar has no word symbol.
void ts_lex_groups_add(TsLexGroups *groups, size_t state, const TsTokenSet *valid, const TsTokenSet *reserved,
                       const TsTokenSet *keywords, const TsRuleSymbol *word, const TsCoincidentTokens *coincident,
                       const TsTokenConflictStatus *conflicts);

#ifdef __cplusplus
}
#endif

#endif
