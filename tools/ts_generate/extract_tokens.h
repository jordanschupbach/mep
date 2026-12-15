#ifndef MEP_TS_GENERATE_EXTRACT_TOKENS_H
#define MEP_TS_GENERATE_EXTRACT_TOKENS_H

#include "base/array.h"
#include "rule_view.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum TsExtractKind {
    TS_EXTRACT_HIDDEN, TS_EXTRACT_AUXILIARY, TS_EXTRACT_ANONYMOUS, TS_EXTRACT_NAMED,
} TsExtractKind;

typedef struct TsExtractVariable {
    StrView name;
    TsExtractKind kind;
    void *rule;
} TsExtractVariable;

typedef struct TsExtractRuleList { const void *items; size_t len; } TsExtractRuleList;
typedef struct TsExtractSymbolList { const TsRuleSymbol *items; size_t len; } TsExtractSymbolList;
typedef ARRAY(TsRuleSymbol) TsExtractSymbols;

typedef struct TsExtractOps {
    TsRuleRead read;
    TsMutableRuleRead read_mutable;
    bool (*rules_equal)(const void *left, const void *right, size_t right_index);
    void *(*clone_rule)(const void *rules, size_t index);
    void (*free_rule)(void *rule);
    void (*replace_symbol)(void *rules, size_t index, TsRuleSymbol symbol);
} TsExtractOps;

typedef struct TsExtractInput {
    const TsExtractVariable *variables, *externals;
    size_t variable_count, external_count;
    TsExtractRuleList extras;
    const TsExtractRuleList *reserved;
    size_t reserved_count;
    const TsExtractSymbolList *conflicts;
    size_t conflict_count;
    TsExtractSymbolList supertypes, inlines;
    TsRuleSymbol word;
    bool has_word;
} TsExtractInput;

typedef struct TsExtractToken {
    Str name;
    TsExtractKind kind;
    void *rule;
    size_t uses;
} TsExtractToken;

typedef struct TsExtractExternal {
    StrView name;
    TsExtractKind kind;
    TsRuleSymbol symbol;
    bool has_symbol;
} TsExtractExternal;

typedef struct TsExtractResult {
    ARRAY(TsExtractToken) tokens;
    ARRAY(TsExtractExternal) externals;
    ARRAY(size_t) variables, separators;
    TsExtractSymbols extras, supertypes, inlines;
    ARRAY(TsExtractSymbols) conflicts, reserved;
    TsRuleSymbol word;
    bool has_word;
} TsExtractResult;

void tsgen_extract_result_free(TsExtractResult *result, TsExtractOps ops);
// Rewrites the mutable input rules. On failure the caller discards them.
// Result names for externals borrow input storage or the result's token names.
bool tsgen_extract_tokens(const TsExtractInput *input, TsExtractOps ops, TsExtractResult *out, Str *error);

#ifdef __cplusplus
}
#endif
#endif
