#ifndef MEP_TS_GENERATE_EXPAND_REPEATS_H
#define MEP_TS_GENERATE_EXPAND_REPEATS_H

#include "rule_view.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct TsRepeatVariable {
    void *rule;
    StrView name;
    bool hidden;
    bool promoted;
} TsRepeatVariable;

typedef struct TsRepeatOps {
    TsMutableRuleRead read;
    size_t (*hash)(const void *rules, size_t index);
    bool (*equal)(const void *key, const void *rules, size_t index);
    void *(*clone)(const void *rules, size_t index);
    void (*free_key)(void *key);
    void (*replace_symbol)(void *rules, size_t index, size_t symbol);
    void (*wrap_repeat)(void *context, void *rule, size_t symbol);
    // Auxiliary rules must be stored separately from the input rules until
    // expansion completes. Name and body are borrowed for this call.
    void (*append_auxiliary)(void *context, StrView name, size_t symbol, const void *body);
} TsRepeatOps;

// Expands nested repetition in place, marking hidden repeat-only variables
// promoted. New auxiliary variables are emitted in symbol order.
void tsgen_expand_repeats(TsRepeatVariable *variables, size_t count, TsRepeatOps ops, void *context);

#ifdef __cplusplus
}
#endif
#endif
