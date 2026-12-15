#ifndef MEP_TS_GENERATE_FOLLOW_CLOSURE_H
#define MEP_TS_GENERATE_FOLLOW_CLOSURE_H

#include "first_last.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct TsFollowEdge {
    size_t target;
    const TsTokenSet *lookaheads; // NULL inherits the incoming lookaheads.
    size_t reserved;
} TsFollowEdge;

typedef struct TsFollowInfo {
    TsTokenSet lookaheads;
    size_t reserved;
    bool propagates, present;
} TsFollowInfo;

// Each range lists outgoing edges in production order. Initialize out to zero
// before the first call. Subsequent calls replace its contents.
void ts_follow_closure(const TsProductionRange *ranges, size_t count, const TsFollowEdge *edges,
                       size_t root, TsFollowInfo *out);
void ts_follow_info_clear(TsFollowInfo *info, size_t count);

void ts_follow_merge(TsTokenSet *out, size_t *reserved, const TsTokenSet *tokens, size_t source_reserved);
// A local or inherited token set contributes its reserved ID only when it
// contains the word token. A null inherited set disables propagation.
void ts_follow_apply(TsTokenSet *out, size_t *reserved, const TsTokenSet *local, size_t local_reserved,
                     const TsTokenSet *inherited, size_t inherited_reserved, const TsRuleSymbol *word);

#ifdef __cplusplus
}
#endif

#endif
