#ifndef MEP_TS_GENERATE_INTERN_SYMBOLS_H
#define MEP_TS_GENERATE_INTERN_SYMBOLS_H

#include "base/array.h"
#include "rule_view.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum TsInternSymbolKind { TS_INTERN_NONTERMINAL, TS_INTERN_EXTERNAL } TsInternSymbolKind;

typedef struct TsInternSymbol {
    TsInternSymbolKind kind;
    size_t index;
} TsInternSymbol;

typedef struct TsInternRules { void *items; size_t len; } TsInternRules;
typedef struct TsInternNames { const StrView *items; size_t len; } TsInternNames;
typedef ARRAY(TsInternSymbol) TsInternSymbols;

typedef struct TsInternRuleOps {
    TsMutableRuleRead read;
    void (*replace_symbol)(void *rules, size_t index, TsInternSymbol symbol);
} TsInternRuleOps;

typedef struct TsInternInput {
    TsInternRules variables, externals, extras;
    const StrView *variable_names;
    // A null view denotes an unnamed external. A non-null empty view is a name.
    const StrView *external_names;
    const TsInternRules *reserved;
    size_t reserved_count;
    TsInternNames supertypes, inlines;
    const TsInternNames *conflicts;
    size_t conflict_count;
    StrView word;
    bool has_word;
} TsInternInput;

typedef struct TsInternOutput {
    TsInternSymbols supertypes, inlines;
    ARRAY(TsInternSymbols) conflicts;
    TsInternSymbol word;
    bool has_word;
} TsInternOutput;

bool tsgen_name_is_hidden(StrView name);
void tsgen_intern_output_free(TsInternOutput *output);
// Rewrites the supplied rule collections in traversal order. On failure the
// caller discards those collections. The previous output is replaced only on success.
bool tsgen_intern_symbols(const TsInternInput *input, TsInternRuleOps ops, TsInternOutput *out, Str *error);

#ifdef __cplusplus
}
#endif
#endif
