#include "prolog_lsp_document.h"

#include <stdlib.h>

#include "base/mem.h"
#include "base/sort.h"
#include "lsp_workspace_files.h"

PrologLspDocument *prolog_lsp_document_new(const StrView *lines, size_t count, StrView path) {
    PrologLspDocument *doc = xcalloc(1, sizeof(*doc));
    prolog_lsp_source_init(&doc->source, lines, count);
    Str normalized = lsp_workspace_normalize_path(path);
    Str real = path.len ? lsp_workspace_real_path(str_view(&normalized)) : (Str){0};
    doc->decls = prolog_lsp_file_new(str_view(&normalized), str_view(&real), str_view(&doc->source.text),
                                     doc->source.tree);
    str_free(&normalized);
    str_free(&real);
    return doc;
}

void prolog_lsp_document_free(PrologLspDocument *doc) {
    if (!doc) return;
    prolog_lsp_file_free(doc->decls);
    prolog_lsp_source_free(&doc->source);
    free(doc);
}

TSNode prolog_lsp_document_node(const PrologLspDocument *doc, int line, int col) {
    if (line < 0 || (size_t)line >= doc->source.line_count) return (TSNode){0};
    return prolog_node_at(doc->source.tree, prolog_lsp_source_line(&doc->source, (size_t)line), line, col);
}

PrologLspDocument *prolog_lsp_document_from_text(StrView text, StrView path) {
    ARRAY(StrView) lines = ARRAY_INIT;
    StrView line;
    while (sv_split_next(&text, '\n', &line)) {
        if (line.len && line.ptr[line.len - 1] == '\r') --line.len;
        array_push(&lines, line);
    }
    PrologLspDocument *doc = prolog_lsp_document_new(lines.items, lines.len, path);
    array_free(&lines);
    return doc;
}

static int compare_folds(const void *left, const void *right, void *context) {
    (void)context;
    const PrologFold *a = left, *b = right;
    if (a->start_line != b->start_line) return (a->start_line > b->start_line) - (a->start_line < b->start_line);
    return (a->end_line < b->end_line) - (a->end_line > b->end_line);
}

PrologFolds prolog_lsp_document_folds(const PrologLspDocument *doc) {
    PrologFolds folds = prolog_lsp_clause_folds(str_view(&doc->source.text), doc->source.tree);
    const PrologDocBlocks *blocks = &doc->decls->native.blocks;
    for (size_t i = 0; i < blocks->len; ++i) {
        const PrologDocBlock *block = &blocks->items[i];
        if (block->end_line > block->start_line)
            array_push(&folds, ((PrologFold){block->start_line, block->end_line, "comment"}));
    }
    sort_like_std(folds.items, folds.len, sizeof(PrologFold), compare_folds, NULL);
    return folds;
}
