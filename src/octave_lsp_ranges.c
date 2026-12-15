#include "octave_lsp_ranges.h"

void octave_lsp_token_range(const OctaveLexToken *token, OctaveLspRange *range) {
    const int width = token->end > token->begin ? token->end - token->begin : 0;
    *range = (OctaveLspRange){token->line, token->col, token->line, token->col + width};
}

static void position_of(const int *starts, size_t count, int offset, int *line, int *col) {
    size_t first = 0, end = count;
    while (first < end) {
        const size_t middle = first + (end - first) / 2;
        if (offset < starts[middle])
            end = middle;
        else
            first = middle + 1;
    }
    const size_t index = first ? first - 1 : 0;
    *line = (int)index;
    *col = offset - (count ? starts[index] : 0);
}

bool octave_lsp_node_range(const OctaveAstNode *node, const OctaveTokenBuffer *tokens, const int *line_starts,
                           size_t line_count, OctaveLspRange *range) {
    int first = node->first, last = node->last;
    if (first < 0 || last < first || (size_t)last >= tokens->len) return false;
    while (first <= last && tokens->items[first].synthetic) ++first;
    while (last >= first && (tokens->items[last].synthetic || tokens->items[last].kind == OCTAVE_TOKEN_Newline)) --last;
    if (first > last) return false;
    position_of(line_starts, line_count, tokens->items[first].begin, &range->line, &range->col);
    position_of(line_starts, line_count, tokens->items[last].end, &range->end_line, &range->end_col);
    return true;
}

int octave_lsp_token_at(const OctaveTokenBuffer *tokens, int line, int col) {
    for (size_t i = 0; i < tokens->len; ++i) {
        const OctaveLexToken *token = &tokens->items[i];
        if (token->synthetic || token->line != line) continue;
        if (token->kind != OCTAVE_TOKEN_Name && token->kind != OCTAVE_TOKEN_FcnHandle &&
            token->kind != OCTAVE_TOKEN_StructElt)
            continue;
        const int begin = token->col + (token->kind == OCTAVE_TOKEN_FcnHandle ? 1 : 0);
        const int end = token->col + (token->end - token->begin);
        if (begin <= col && col <= end) return (int)i;
    }
    return -1;
}
