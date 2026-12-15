#include "first_last.h"

#include "base/mem.h"

typedef ARRAY(size_t) PendingSymbols;

static void collect_end(const TsProductionRange *ranges, const TsProductionEnds *productions,
                        size_t root, bool first, bool *visited, PendingSymbols *pending,
                        TsTokenSet *tokens, size_t *reserved) {
    visited[root] = true;
    array_push(pending, root);
    while (pending->len) {
        const TsProductionRange range = ranges[array_pop(pending)];
        for (size_t i = 0; i < range.count; ++i) {
            const TsProductionEnds production = productions[range.start + i];
            const TsRuleSymbol symbol = first ? production.first : production.last;
            if (first && production.first_reserved > *reserved) *reserved = production.first_reserved;
            if (symbol.kind == TS_RULE_TERMINAL) {
                ts_tokens_insert(tokens, TS_TOKEN_TERMINAL, symbol.index);
            } else if (symbol.kind == TS_RULE_EXTERNAL) {
                ts_tokens_insert(tokens, TS_TOKEN_EXTERNAL, symbol.index);
            } else if (symbol.kind == TS_RULE_NONTERMINAL && !visited[symbol.index]) {
                visited[symbol.index] = true;
                array_push(pending, symbol.index);
            }
        }
    }
}

void ts_first_last_build(const TsProductionRange *ranges, size_t count, const TsProductionEnds *productions,
                         TsFirstLast *out) {
    bool *visited = xcalloc(count, sizeof(*visited));
    PendingSymbols pending = ARRAY_INIT;
    for (size_t i = 0; i < count; ++i) {
        memset(visited, 0, count * sizeof(*visited));
        collect_end(ranges, productions, i, true, visited, &pending, &out[i].first, &out[i].reserved);
        memset(visited, 0, count * sizeof(*visited));
        collect_end(ranges, productions, i, false, visited, &pending, &out[i].last, &out[i].reserved);
    }
    array_free(&pending);
    free(visited);
}

void ts_first_last_free(TsFirstLast *sets, size_t count) {
    for (size_t i = 0; i < count; ++i) {
        ts_tokens_free(&sets[i].first);
        ts_tokens_free(&sets[i].last);
    }
}
