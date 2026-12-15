#ifndef MEP_OCTAVE_LSP_RANGES_H
#define MEP_OCTAVE_LSP_RANGES_H

#include "base/defaults.h"
#include "octave_parser.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct OctaveLspRange {
    int line MEP_DEFAULT(0), col MEP_DEFAULT(0), end_line MEP_DEFAULT(0), end_col MEP_DEFAULT(0);
} OctaveLspRange;

void octave_lsp_token_range(const OctaveLexToken *token, OctaveLspRange *range);
bool octave_lsp_node_range(const OctaveAstNode *node, const OctaveTokenBuffer *tokens, const int *line_starts,
                           size_t line_count, OctaveLspRange *range);
int octave_lsp_token_at(const OctaveTokenBuffer *tokens, int line, int col);

#ifdef __cplusplus
}
#endif
#endif
