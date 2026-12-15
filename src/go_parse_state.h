#ifndef MEP_GO_PARSE_STATE_H
#define MEP_GO_PARSE_STATE_H

#include "go_parse.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct GoParseState {
    GoAstStorage *nodes;
    GoLineOffsets lines;
    GoParseErrors errors;
    int size, depth, max_depth, sync_pos, sync_count;
    bool all_errors;
} GoParseState;

void go_parse_state_init(GoParseState *state, StrView source, bool all_errors, int max_depth);
void go_parse_state_free(GoParseState *state);
/** @brief Lazily creates the parser's arena and returns a borrowed reference. */
GoAstStorage *go_parse_nodes(GoParseState *state);
/** @brief Transfers the AST arena to the result owner. */
GoAstStorage *go_parse_take_nodes(GoParseState *state);
/** @brief Records a scanner diagnostic, which is exempt from the parser error limit. */
void go_parse_scanner_error(GoParseState *state, int offset, StrView message);
/** @brief Records or suppresses a syntax diagnostic. False requests parser bailout. */
bool go_parse_syntax_error(GoParseState *state, int pos, StrView message);
void go_parse_sort_errors(GoParseState *state);
/** @brief Enters a recursive rule or records the nesting diagnostic and requests bailout. */
bool go_parse_enter(GoParseState *state, int pos);
void go_parse_leave(GoParseState *state, int levels);
/** @brief Applies the bounded retry rule to a token in the parser's synchronization set. */
bool go_parse_sync(GoParseState *state, int pos, GoToken token, const uint64_t set[2]);
/** @brief Computes a scanner token's exclusive end from its physical source spelling. */
int go_parse_token_end(StrView source, GoToken token, int pos, int string_end, StrView literal);

#ifdef __cplusplus
}
#endif
#endif
