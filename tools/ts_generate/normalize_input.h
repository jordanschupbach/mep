#ifndef MEP_TS_GENERATE_NORMALIZE_INPUT_H
#define MEP_TS_GENERATE_NORMALIZE_INPUT_H

#include "default_aliases.h"
#include "node_summary.h"
#include "parse_grammar.h"
#include "process_inlines.h"
#include "intern_symbols.h"
#include "extract_tokens.h"
#include "flatten_grammar.h"
#include "nfa_build.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct TsNormalizedRule {
    TsRuleView view;
    StrView flags;
} TsNormalizedRule;

// The tree is allocated in the supplied arena. Text borrows the parsed rule.
TsNormalizedRule ts_normalize_rule(const TsRule *rule, Arena *arena);

typedef struct TsNormalizedInput {
    TsNormalizedRule *variables, *externals, *extras;
    TsInternRules *reserved;
    const StrView *external_names;
    TsInternOutput symbols;
} TsNormalizedInput;

// Normalizes, validates, and interns rules before importing them into the
// generator. The input and arena must remain alive until the import finishes.
bool ts_normalize_input(const TsGrammar *grammar, Arena *arena, TsNormalizedInput *out, Str *error);

// Extracts tokens directly from the normalized tree and remaps its symbols.
bool ts_extract_input(const TsGrammar *grammar, TsNormalizedInput *normalized, Arena *arena,
                      TsExtractResult *out, Str *error);
void ts_extract_input_free(TsExtractResult *result);

typedef ARRAY(TsExtractVariable) TsExpandedVariables;

// Expands repeats on the C syntax tree. Auxiliary names and rules borrow
// the caller's arena. The output array itself must be freed by the caller.
void ts_expand_input_repeats(const TsGrammar *grammar, TsNormalizedInput *normalized,
                             TsExtractResult *extracted, Arena *arena, TsExpandedVariables *out);

bool ts_flatten_input(const TsGrammar *grammar, const TsExtractResult *extracted, const TsExpandedVariables *expanded,
                      Arena *arena, TsFlatGrammar *out, Str *error);

typedef struct TsExpandedToken {
    StrView name;
    TsExtractKind kind;
    TsLexToken token;
} TsExpandedToken;

typedef struct TsExpandedLexical {
    TsNfa nfa;
    ARRAY(TsExpandedToken) tokens;
} TsExpandedLexical;

bool ts_expand_input_tokens(const TsNormalizedInput *normalized, const TsExtractResult *extracted,
                            Arena *arena, TsExpandedLexical *out, Str *error);
void ts_expanded_lexical_free(TsExpandedLexical *lexical);

// Canonicalizes default aliases in the flattened productions before expanding inline rules.
bool ts_finalize_input_productions(TsFlatGrammar *flat, const TsExtractResult *extracted,
                                   const TsExpandedVariables *expanded, Arena *arena,
                                   TsDefaultAliases *aliases, TsInlineResult *inlines, Str *error);

// Builds summaries from the finalized productions and appends node-types JSON to rendered.
bool ts_build_input_node_types(const TsFlatGrammar *flat, const TsExtractResult *extracted,
                               const TsExpandedVariables *expanded, const TsDefaultAliases *aliases,
                               Arena *arena, TsNodeSummaries *summaries, Str *rendered, Str *error);

#ifdef __cplusplus
}
#endif

#endif
