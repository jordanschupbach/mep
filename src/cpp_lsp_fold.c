#include "cpp_lsp_fold.h"

#include "base/sort.h"
#include "cpp_pp_driver.h"

static void add(CppFoldRanges *out, int start, int end, const char *kind) {
    if (end > start) array_push(out, ((CppFoldRange){start, end, kind}));
}

static void brace_folds(const CppLexResult *lex, CppFoldRanges *out) {
    ARRAY(int) open = {0};
    for (size_t i = 0; i < lex->tokens.len; i++) {
        const CppLexToken *token = &lex->tokens.items[i];
        if (token->kind != CPP_LEX_OP || token->directive_line >= 0) continue;
        if (sv_eq_cstr(token->text, "{")) {
            array_push(&open, token->start.line);
        } else if (open.len && sv_eq_cstr(token->text, "}")) {
            add(out, open.items[--open.len], token->start.line, "");
        }
    }
    array_free(&open);
}

static void comment_folds(const CppLexResult *lex, CppFoldRanges *out) {
    ARRAY(int) own_line = {0};
    for (size_t i = 0; i < lex->comments.len; i++) {
        const CppLexComment *comment = &lex->comments.items[i];
        if (comment->block) add(out, comment->start.line, comment->end.line, "comment");
        else if (comment->own_line) array_push(&own_line, comment->start.line);
    }
    for (size_t start = 0; start < own_line.len;) {
        size_t end = start;
        while (end + 1 < own_line.len && (int64_t)own_line.items[end + 1] - own_line.items[end] == 1) end++;
        add(out, own_line.items[start], own_line.items[end], "comment");
        start = end + 1;
    }
    array_free(&own_line);
}

static int compare(const void *lhs, const void *rhs, void *context) {
    (void)context;
    const CppFoldRange *a = lhs, *b = rhs;
    if (a->start_line != b->start_line) return a->start_line < b->start_line ? -1 : 1;
    return (b->end_line > a->end_line) - (b->end_line < a->end_line);
}

void cpp_lsp_folds(const StrView *lines, size_t count, CppFoldRanges *out) {
    CppLexResult lex = cpp_lex(lines, count, false, true);
    CppPpDriver pp;
    cpp_pp_run_lexed(&pp, &lex, count, NULL, 0, false);
    brace_folds(&lex, out);

    int first_include = -1, last_include = -1;
    bool include_block_done = false;
    for (size_t i = 0; i < pp.directives.len; i++) {
        const CppPpDirective *directive = &pp.directives.items[i];
        const int line = directive->start.line;
        add(out, line, directive->end_directive_line, "region");
        if (include_block_done || directive->kind != CPP_PP_INCLUDE || !directive->active) continue;
        if (first_include < 0) first_include = line;
        else if ((int64_t)line - last_include > 2) {
            include_block_done = true;
            continue;
        }
        last_include = line;
    }
    comment_folds(&lex, out);
    add(out, first_include, last_include, "imports");
    sort_stable(out->items, out->len, sizeof *out->items, compare, NULL);
    cpp_pp_driver_free(&pp);
    cpp_lex_free(&lex);
}

void cpp_lsp_folds_free(CppFoldRanges *folds) { array_free(folds); }
