#ifndef MEP_C_LSP_COMPLETION_H
#define MEP_C_LSP_COMPLETION_H

#include "base/array.h"
#include "base/map.h"
#include "c_ast_fields.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct CLspCandidate {
    Str label, detail, documentation;
    int kind;
} CLspCandidate;

typedef struct CLspCandidates {
    ARRAY(CLspCandidate) entries;
    int start, end;
} CLspCandidates;

void c_lsp_complete(const StrView *lines, size_t count, CPos cursor, StrView directory, CLspCandidates *out);
void c_lsp_candidates_free(CLspCandidates *candidates);

#ifdef __cplusplus
}
#endif
#endif
