#include "follow_closure.h"

typedef struct FollowWork {
    size_t target;
    const TsTokenSet *lookaheads;
    size_t reserved;
    bool propagates;
} FollowWork;

typedef ARRAY(FollowWork) FollowStack;

void ts_follow_info_clear(TsFollowInfo *info, size_t count) {
    for (size_t i = 0; i < count; ++i) {
        ts_tokens_free(&info[i].lookaheads);
        info[i] = (TsFollowInfo){0};
    }
}

void ts_follow_closure(const TsProductionRange *ranges, size_t count, const TsFollowEdge *edges,
                       size_t root, TsFollowInfo *out) {
    ts_follow_info_clear(out, count);
    const TsTokenSet empty = {0};
    FollowStack stack = ARRAY_INIT;
    array_push(&stack, ((FollowWork){root, &empty, 0, true}));
    while (stack.len) {
        const FollowWork entry = array_pop(&stack);
        TsFollowInfo *info = &out[entry.target];
        info->present = true;
        bool changed = ts_tokens_union(&info->lookaheads, entry.lookaheads);
        if (entry.reserved > info->reserved) {
            info->reserved = entry.reserved;
            changed = true;
        }
        if (entry.propagates && !info->propagates) {
            info->propagates = true;
            changed = true;
        }
        if (!changed) continue;

        const TsProductionRange range = ranges[entry.target];
        for (size_t i = 0; i < range.count; ++i) {
            const TsFollowEdge edge = edges[range.start + i];
            const FollowWork next = edge.lookaheads ? (FollowWork){edge.target, edge.lookaheads, edge.reserved, false}
                                                   : (FollowWork){edge.target, entry.lookaheads, entry.reserved, entry.propagates};
            array_push(&stack, next);
        }
    }
    array_free(&stack);
}

static bool contains_word(const TsTokenSet *tokens, const TsRuleSymbol *word) {
    if (!word) return false;
    if (word->kind == TS_RULE_TERMINAL) return ts_tokens_contains(tokens, TS_TOKEN_TERMINAL, word->index);
    if (word->kind == TS_RULE_EXTERNAL) return ts_tokens_contains(tokens, TS_TOKEN_EXTERNAL, word->index);
    if (word->kind == TS_RULE_END) return tokens->eof;
    if (word->kind == TS_RULE_END_OF_EXTRA) return tokens->end_of_extra;
    return false;
}

void ts_follow_merge(TsTokenSet *out, size_t *reserved, const TsTokenSet *tokens, size_t source_reserved) {
    ts_tokens_union(out, tokens);
    if (*reserved < source_reserved) *reserved = source_reserved;
}

void ts_follow_apply(TsTokenSet *out, size_t *reserved, const TsTokenSet *local, size_t local_reserved,
                     const TsTokenSet *inherited, size_t inherited_reserved, const TsRuleSymbol *word) {
    ts_follow_merge(out, reserved, local, contains_word(local, word) ? local_reserved : 0);
    if (inherited)
        ts_follow_merge(out, reserved, inherited, contains_word(inherited, word) ? inherited_reserved : 0);
}
