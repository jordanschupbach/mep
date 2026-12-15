#ifndef MEP_TS_GENERATE_TABLE_TOKENS_H
#define MEP_TS_GENERATE_TABLE_TOKENS_H

#include "coincident_tokens.h"
#include "rule_view.h"
#include "token_conflicts.h"

#ifdef __cplusplus
extern "C" {
#endif

// Use SIZE_MAX for word when no internal terminal serves as the word token.
void ts_recovery_tokens(const TsCoincidentTokens *coincident, const TsTokenConflictStatus *conflicts,
                        const TsTokenSet *keywords, size_t word, TsTokenSet *out);
void ts_fragile_tokens(const TsTokenSet *valid, size_t count, const TsTokenConflictStatus *conflicts, TsTokenSet *out);

// The output has space for EOF and every used symbol. word is the preferred
// terminal index, or SIZE_MAX when there is no preference.
size_t ts_order_used_symbols(const TsTokenSet *used, const uint8_t *nonterminals, size_t nonterminal_count,
                             size_t word, TsRuleSymbol *out);

#ifdef __cplusplus
}
#endif

#endif
