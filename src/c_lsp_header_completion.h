#ifndef MEP_C_LSP_HEADER_COMPLETION_H
#define MEP_C_LSP_HEADER_COMPLETION_H

#include "base/array.h"
#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct CLspHeaderCandidate {
    Str label;
    const char *detail;
    bool directory;
} CLspHeaderCandidate;

typedef struct CLspHeaderCompletions {
    ARRAY(CLspHeaderCandidate) candidates;
    int start, end;
} CLspHeaderCompletions;

bool c_lsp_matches_prefix(StrView candidate, StrView prefix);
CLspHeaderCompletions c_lsp_complete_header(StrView text, int col, bool angled, StrView directory);
void c_lsp_header_completions_free(CLspHeaderCompletions *result);

#ifdef __cplusplus
}
#endif
#endif
