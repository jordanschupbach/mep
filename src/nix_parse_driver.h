#ifndef MEP_NIX_PARSE_DRIVER_H
#define MEP_NIX_PARSE_DRIVER_H

#include "base/str.h"
#include "nix_parse_tables.h"
#include "nix_parse_lexer.h"

#ifdef __cplusplus
extern "C" {
#endif

// Returns a shift, reduction, or NIX_PARSE_EXPLICIT_ERROR. The token is
// ignored in states with only a default action.
int nix_parse_next_action(int state, int token);

// Probes recovery without changing the caller's stack. Returns the
// number of tokens shifted, or the token count when the parse accepts.
size_t nix_parse_simulate(const int *states, size_t state_count, const int *tokens, size_t token_count);

// Caller owns the resulting diagnostic text.
Str nix_parse_syntax_message(int state, int token);

typedef struct NixParseLoc {
    int begin, end;
} NixParseLoc;

// The caller owns the semantic stack. It starts with one empty entry,
// appends on shift, and replaces the RHS on reduction (or discards it when
// push_result is false). RHS locations are borrowed for the callback.
typedef struct NixParseActions {
    void *context;
    void (*shift)(void *context, const NixLexToken *token);
    void (*reduce)(void *context, int rule, const NixParseLoc *rhs, size_t count,
                   NixParseLoc result, bool push_result);
    void (*lexer_error)(void *context, const NixLexToken *token);
    void (*syntax_error)(void *context, int state, const NixLexToken *token);
} NixParseActions;

// Consumes a stream from nix_parse_lex. False leaves the surviving
// semantic stack available to the caller for an error-fragment tree.
bool nix_parse_drive(NixParseLexed lexed, const NixParseActions *actions);

#ifdef __cplusplus
}
#endif
#endif
