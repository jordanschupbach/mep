#ifndef MEP_TS_GENERATE_FIRST_LAST_H
#define MEP_TS_GENERATE_FIRST_LAST_H

#include "rule_view.h"
#include "token_set.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct TsProductionEnds {
    TsRuleSymbol first, last;
    size_t first_reserved;
} TsProductionEnds;

typedef struct TsProductionRange {
    size_t start, count;
} TsProductionRange;

typedef struct TsFirstLast {
    TsTokenSet first, last;
    size_t reserved;
} TsFirstLast;

// Ranges index nonempty productions, grouped by their owning nonterminal.
// out contains one zero-initialized entry per nonterminal.
void ts_first_last_build(const TsProductionRange *ranges, size_t count, const TsProductionEnds *productions,
                         TsFirstLast *out);
void ts_first_last_free(TsFirstLast *sets, size_t count);

#ifdef __cplusplus
}
#endif

#endif
