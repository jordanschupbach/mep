#ifndef MEP_NIX_FORMAT_EXPR_H
#define MEP_NIX_FORMAT_EXPR_H

#include "nix_format_syntax.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum NixFmtReduction {
    NIX_FMT_APPLY,
    NIX_FMT_PREFIX,
    NIX_FMT_MEMBER_CHECK,
    NIX_FMT_INFIX,
} NixFmtReduction;

// The precedence parser owns the grammar and controls backtracking. The
// reader supplies annotated tokens, terms and selectors. Handles belong to
// the reader and remain valid until nixfmt_parse_operators returns.
typedef struct NixFmtExprReader {
    void *context;
    void (*save)(void *context);
    void (*finish)(void *context, bool commit);
    const NixFmtExpr *(*term)(void *context);
    const NixFmtLeaf *(*op)(void *context, NixFmtTokenKind token);
    NixFmtSelectors (*selectors)(void *context);
    const NixFmtExpr *(*reduce)(void *context, NixFmtReduction kind, const NixFmtExpr *left,
                               const NixFmtLeaf *op, const NixFmtExpr *right, NixFmtSelectors selectors);
} NixFmtExprReader;

const NixFmtExpr *nixfmt_parse_operators(const NixFmtExprReader *reader);

#ifdef __cplusplus
}
#endif
#endif
