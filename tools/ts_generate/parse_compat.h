#ifndef MEP_TS_GENERATE_PARSE_COMPAT_H
#define MEP_TS_GENERATE_PARSE_COMPAT_H

#include "parse_state_groups.h"
#include "rule_view.h"
#include "token_conflicts.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum TsParseActionKind {
    TS_PARSE_ACCEPT, TS_PARSE_SHIFT, TS_PARSE_SHIFT_EXTRA, TS_PARSE_RECOVER, TS_PARSE_REDUCE,
} TsParseActionKind;

typedef struct TsParseActionView {
    TsParseActionKind kind;
    size_t state;
    bool is_repetition;
    TsRuleSymbol symbol;
    size_t child_count;
    int32_t dynamic_precedence;
    size_t production_id;
} TsParseActionView;

typedef struct TsParseTerminalView {
    TsRuleSymbol symbol;
    const TsParseActionView *actions;
    size_t count;
} TsParseTerminalView;

typedef struct TsParseGotoView {
    size_t symbol, state;
    bool shift_extra;
} TsParseGotoView;

// The terminal and goto arrays are sorted by symbol.
typedef struct TsParseStateView {
    const TsParseTerminalView *terminals;
    size_t terminal_count;
    const TsParseGotoView *gotos;
    size_t goto_count;
    const TsTokenSet *reserved;
} TsParseStateView;

typedef struct TsParseCompat {
    const TsParseStateView *states;
    const TsTokenSet *keywords, *external_partners;
    const TsTokenConflictStatus *conflicts;
    size_t token_count;
    const TsRuleSymbol *word;
} TsParseCompat;

bool ts_parse_states_conflict(void *context, size_t left, size_t right, const size_t *groups);
bool ts_parse_successors_differ(void *context, size_t left, size_t right, const size_t *groups);

#ifdef __cplusplus
}
#endif

#endif
