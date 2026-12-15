#ifndef MEP_TS_GENERATE_NFA_BUILD_H
#define MEP_TS_GENERATE_NFA_BUILD_H

#include "base/str.h"
#include "nfa.h"
#include "regex_hir.h"
#include "rule_view.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct TsNfaBuild {
    TsNfa *nfa;
    bool separator;
    int32_t precedence;
} TsNfaBuild;

bool ts_nfa_expand_literal(TsNfaBuild build, StrView literal, uint32_t next);
void ts_nfa_push_alternatives(TsNfa *nfa, uint32_t *ids, size_t count);

// On failure, the NFA is unchanged and error receives the parser diagnostic
// or an unsupported-assertion diagnostic. On success, expanded indicates
// whether the expansion provided an entry state.
bool ts_nfa_expand_pattern(TsNfaBuild build, StrView pattern, bool case_insensitive, uint32_t next,
                          bool *expanded, Str *error);
bool ts_nfa_expand_hir(TsNfaBuild build, const TsRegexHir *hir, uint32_t next, bool *expanded);

typedef struct TsLexToken {
    uint32_t start_state;
    int32_t implicit_precedence;
} TsLexToken;

// Appends a token, including its optional leading separators. On failure the
// NFA and output token retain their prior contents and error receives a diagnostic.
bool ts_nfa_expand_token(TsNfa *nfa, TsRuleRead read, TsRuleView rule, TsRuleView separator, size_t variable,
                         StrView name, TsLexToken *token, Str *error);

#ifdef __cplusplus
}
#endif
#endif
