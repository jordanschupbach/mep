#ifndef MEP_TS_GENERATE_TOKEN_CONFLICTS_H
#define MEP_TS_GENERATE_TOKEN_CONFLICTS_H

#include "nfa.h"
#include "token_set.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct TsConflictToken {
    uint32_t start;
    int32_t implicit_precedence;
} TsConflictToken;

typedef struct TsTokenConflictStatus {
    bool matches_prefix;
    bool does_match_continuation;
    bool does_match_valid_continuation;
    bool does_match_separators;
    bool matches_same_string;
    bool matches_different_string;
} TsTokenConflictStatus;

static inline bool ts_conflict_exists(TsTokenConflictStatus status) {
    return status.does_match_valid_continuation || status.does_match_separators || status.matches_same_string;
}

static inline bool ts_conflict_overlaps(TsTokenConflictStatus status) {
    return status.does_match_separators || status.matches_prefix || status.matches_same_string ||
           status.does_match_continuation;
}

bool ts_conflict_status_equal(TsTokenConflictStatus left, TsTokenConflictStatus right);
bool ts_conflict_prefer_token(TsNfaCompletion left, int32_t left_implicit,
                              TsNfaCompletion right, int32_t right_implicit);
bool ts_conflict_prefer_transition(int32_t precedence, bool separator, const uint32_t *states, size_t count,
                                   int32_t completed_precedence, bool has_separator, uint32_t first, uint32_t last);

// Tokens are in increasing NFA start-state order. Each state belongs to the
// first token whose start is at or after that state. The caller supplies a
// count-by-count row-major output matrix and one following set per token.
void ts_conflict_build(const TsNfa *nfa, const TsConflictToken *tokens, const TsTokenSet *const *following,
                       size_t count, TsTokenConflictStatus *out);

#ifdef __cplusplus
}
#endif
#endif
