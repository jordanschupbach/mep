#include "c_lsp_folds.h"

#include "base/sort.h"
#include "c_ast_frontend.h"

static void brace_folds(CLspFoldRanges *out, const CLspFoldBrace *braces, size_t count) {
    ARRAY(int) open = ARRAY_INIT;
    for (size_t i = 0; i < count; i++) {
        if (braces[i].opens) {
            array_push(&open, braces[i].line);
        } else if (open.len) {
            const int start = array_pop(&open);
            if (braces[i].line > start) {
                array_push(out, ((CLspFoldRange){start, braces[i].line - 1, C_LSP_FOLD_REGION}));
            }
        }
    }
    array_free(&open);
}

static bool include_gap(const StrView *lines, size_t line_count, int from, int to) {
    for (int line = from; line < to; line++) {
        if (line < 0 || (size_t)line >= line_count) continue;
        const StrView text = sv_trim(lines[line]);
        if (text.len && !sv_starts_with(text, SV_LIT("//")) && !sv_starts_with(text, SV_LIT("/*")) &&
            text.ptr[0] != '*' && text.ptr[0] != '#') return false;
    }
    return true;
}

static void directive_folds(CLspFoldRanges *out, const StrView *lines, size_t line_count,
                            const CLspFoldDirective *directives, size_t count) {
    for (size_t i = 0; i < count; i++) {
        const CLspFoldDirective *directive = &directives[i];
        if (!directive->conditional || directive->matching_end < 0 || (size_t)directive->matching_end >= count) {
            continue;
        }
        const int end = directives[directive->matching_end].line;
        if (end > directive->end_line) {
            array_push(out, ((CLspFoldRange){directive->line, end - 1, C_LSP_FOLD_REGION}));
        }
    }

    int start = -1;
    int end = -1;
    for (size_t i = 0; i < count; i++) {
        const CLspFoldDirective *directive = &directives[i];
        if (!directive->include) continue;
        if (start < 0) {
            start = directive->line;
        } else if (!include_gap(lines, line_count, end + 1, directive->line)) {
            break;
        }
        end = directive->end_line;
    }
    if (start >= 0 && end > start) array_push(out, ((CLspFoldRange){start, end, C_LSP_FOLD_IMPORTS}));
}

static void comment_folds(CLspFoldRanges *out, const CLspFoldComment *comments, size_t count) {
    for (size_t i = 0; i < count; i++) {
        const CLspFoldComment *comment = &comments[i];
        if (comment->block) {
            if (comment->end_line > comment->line) {
                array_push(out, ((CLspFoldRange){comment->line, comment->end_line, C_LSP_FOLD_COMMENT}));
            }
            continue;
        }
        if (!comment->own_line) continue;
        size_t last = i;
        while (last + 1 < count && !comments[last + 1].block && comments[last + 1].own_line &&
               comments[last + 1].line == comments[last].line + 1) {
            last++;
        }
        if (last > i) array_push(out, ((CLspFoldRange){comment->line, comments[last].line, C_LSP_FOLD_COMMENT}));
        i = last;
    }
}

static int compare_start(const void *a, const void *b, void *context) {
    (void)context;
    const CLspFoldRange *left = a;
    const CLspFoldRange *right = b;
    return (left->start > right->start) - (left->start < right->start);
}

CLspFoldRanges c_lsp_collect_folds(const StrView *lines, size_t line_count, const CLspFoldBrace *braces, size_t brace_count,
                                  const CLspFoldDirective *directives, size_t directive_count,
                                  const CLspFoldComment *comments, size_t comment_count) {
    CLspFoldRanges result = ARRAY_INIT;
    brace_folds(&result, braces, brace_count);
    directive_folds(&result, lines, line_count, directives, directive_count);
    comment_folds(&result, comments, comment_count);
    sort_stable(result.items, result.len, sizeof *result.items, compare_start, NULL);
    return result;
}

void c_lsp_fold_ranges_free(CLspFoldRanges *ranges) {
    array_free(ranges);
}

CLspFoldRanges c_lsp_folds(const StrView *lines, size_t line_count) {
    CAstFrontend frontend;
    c_ast_frontend_read(&frontend, lines, line_count);

    ARRAY(CLspFoldBrace) braces = ARRAY_INIT;
    for (size_t i = 0; i < frontend.tokens.len; ++i) {
        const CAstLexToken *token = &frontend.tokens.items[i].token;
        if (token->kind != C_AST_PUNCT || token->directive >= 0) continue;
        bool opens = sv_eq_cstr(token->text, "{");
        if (opens || sv_eq_cstr(token->text, "}"))
            array_push(&braces, ((CLspFoldBrace){token->span.start.line, opens}));
    }

    ARRAY(CLspFoldDirective) directives = ARRAY_INIT;
    for (size_t i = 0; i < frontend.directives.len; ++i) {
        const CAstFrontendDirective *d = &frontend.directives.items[i];
        CAstDirectiveKind kind = d->parsed.kind;
        bool conditional = kind == C_AST_PP_IF || kind == C_AST_PP_IFDEF || kind == C_AST_PP_IFNDEF;
        array_push(&directives, ((CLspFoldDirective){
            d->span.start.line, d->span.end.line, d->matching_end, conditional, kind == C_AST_PP_INCLUDE,
        }));
    }

    ARRAY(CLspFoldComment) comments = ARRAY_INIT;
    for (size_t i = 0; i < frontend.comments.len; ++i) {
        const CAstFrontendComment *c = &frontend.comments.items[i];
        array_push(&comments, ((CLspFoldComment){c->span.start.line, c->span.end.line, c->block, c->own_line}));
    }

    CLspFoldRanges ranges = c_lsp_collect_folds(lines, line_count, braces.items, braces.len,
                                              directives.items, directives.len, comments.items, comments.len);
    array_free(&comments);
    array_free(&directives);
    array_free(&braces);
    c_ast_frontend_free(&frontend);
    return ranges;
}

StrView c_lsp_fold_kind_name(CLspFoldKind kind) {
    if (kind == C_LSP_FOLD_IMPORTS) return SV_LIT("imports");
    if (kind == C_LSP_FOLD_COMMENT) return SV_LIT("comment");
    return SV_LIT("");
}
