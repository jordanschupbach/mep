#ifndef MEP_OCTAVE_LSP_RANGES_H
#define MEP_OCTAVE_LSP_RANGES_H

#include "octave_parser.h"

typedef struct OctaveLspRange {
    int line /* default: 0 */, col /* default: 0 */, end_line /* default: 0 */, end_col /* default: 0 */;
} OctaveLspRange;

void octave_lsp_token_range(const OctaveLexToken *token, OctaveLspRange *range);
bool octave_lsp_node_range(const OctaveAstNode *node, const OctaveTokenBuffer *tokens, const int *line_starts,
                           size_t line_count, OctaveLspRange *range);
int octave_lsp_token_at(const OctaveTokenBuffer *tokens, int line, int col);

#endif
