#ifndef MEP_TS_GENERATE_DEFAULT_ALIASES_H
#define MEP_TS_GENERATE_DEFAULT_ALIASES_H

#include "flatten_grammar.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct TsDefaultAlias {
    TsRuleSymbol symbol;
    StrView value;
    bool named;
} TsDefaultAlias;

typedef ARRAY(TsDefaultAlias) TsDefaultAliases;

typedef struct TsAliasGrammar {
    size_t terminal_count, external_count;
    const TsRuleSymbol *inlines, *extras;
    size_t inline_count, extra_count;
} TsAliasGrammar;

// On success replaces output, and clears step aliases covered by a default.
// Alias strings in the output borrow the same storage as the production steps.
bool tsgen_extract_default_aliases(TsFlatGrammar *grammar, TsAliasGrammar inputs, TsDefaultAliases *out, Str *error);

#ifdef __cplusplus
}
#endif
#endif
