#include "maxima_lsp_folds.h"

static void add_fold(MxLspFolds *folds, MxLexRange range, bool comment) {
    if (range.end_line <= range.line) return;
    for (size_t i = 0; i < folds->len; ++i) {
        const MxLspFold *fold = &folds->items[i];
        if (fold->start_line == range.line && fold->end_line == range.end_line) return;
    }
    array_push(folds, ((MxLspFold){range.line, range.end_line, comment}));
}

static int compare_folds(const void *left, const void *right) {
    const MxLspFold *a = left;
    const MxLspFold *b = right;
    if (a->start_line != b->start_line) return a->start_line < b->start_line ? -1 : 1;
    return (a->end_line < b->end_line) - (a->end_line > b->end_line);
}

MxLspFolds mx_lsp_folds(const MxDocument *doc) {
    MxLspFolds folds = ARRAY_INIT;
    for (size_t i = 0; i < doc->statements.len; ++i) add_fold(&folds, doc->statements.items[i].range, false);
    for (size_t i = 0; i < doc->nodes.len; ++i) {
        const MxAstNode *node = &doc->nodes.items[i];
        switch (node->kind) {
            case MX_READER_CALL:
            case MX_READER_LIST:
            case MX_READER_SET:
            case MX_READER_PAREN:
            case MX_READER_DO:
            case MX_READER_IF:
                add_fold(&folds, node->range, false);
                break;
            default:
                break;
        }
    }
    for (size_t i = 0; i < doc->tokens.comments.len; ++i) {
        add_fold(&folds, doc->tokens.comments.items[i].range, true);
    }
    if (folds.len > 1) qsort(folds.items, folds.len, sizeof(*folds.items), compare_folds);
    return folds;
}

void mx_lsp_folds_free(MxLspFolds *folds) { array_free(folds); }
