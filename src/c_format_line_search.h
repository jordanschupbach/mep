#ifndef MEP_C_FORMAT_LINE_SEARCH_H
#define MEP_C_FORMAT_LINE_SEARCH_H

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum CFmtSearchDecision {
    CFMT_SEARCH_EITHER,
    CFMT_SEARCH_CONTINUE,
    CFMT_SEARCH_BREAK,
    CFMT_SEARCH_DONE,
} CFmtSearchDecision;

typedef struct CFmtLineSearch {
    void *context;
    void *(*clone)(void *context, const void *state);
    CFmtSearchDecision (*decision)(const void *state);
    bool (*visit)(void *context, void *state, bool ignore_stack);
    bool (*can_move)(void *context, const void *state, bool newline);
    bool (*advance)(void *context, void *state, bool newline, bool dry_run, unsigned *penalty);
} CFmtLineSearch;

// The caller owns cloned states and keeps their addresses stable for the search.
unsigned cfmt_search_line(const CFmtLineSearch *search, void *initial, bool dry_run);

#ifdef __cplusplus
}
#endif

#endif
