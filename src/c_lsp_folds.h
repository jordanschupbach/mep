#ifndef MEP_C_LSP_FOLDS_H
#define MEP_C_LSP_FOLDS_H

#include "base/array.h"
#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum CLspFoldKind {
    C_LSP_FOLD_REGION,
    C_LSP_FOLD_IMPORTS,
    C_LSP_FOLD_COMMENT,
} CLspFoldKind;

typedef struct CLspFoldRange {
    int start, end;
    CLspFoldKind kind;
} CLspFoldRange;

typedef ARRAY(CLspFoldRange) CLspFoldRanges;

typedef struct CLspFoldBrace {
    int line;
    bool opens;
} CLspFoldBrace;

typedef struct CLspFoldDirective {
    int line, end_line;
    int matching_end;
    bool conditional, include;
} CLspFoldDirective;

typedef struct CLspFoldComment {
    int line, end_line;
    bool block, own_line;
} CLspFoldComment;

// The lexical records are borrowed in source order. The caller frees the result.
CLspFoldRanges c_lsp_collect_folds(const StrView *lines, size_t line_count, const CLspFoldBrace *braces, size_t brace_count,
                                  const CLspFoldDirective *directives, size_t directive_count,
                                  const CLspFoldComment *comments, size_t comment_count);
CLspFoldRanges c_lsp_folds(const StrView *lines, size_t line_count);
StrView c_lsp_fold_kind_name(CLspFoldKind kind);
void c_lsp_fold_ranges_free(CLspFoldRanges *ranges);

#ifdef __cplusplus
}
#endif
#endif
