#ifndef MEP_LISP_LSP_LAMBDA_H
#define MEP_LISP_LSP_LAMBDA_H

#include "lisp_lsp_analysis_node.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct LispLspLambdaShape {
    int required, optional;
    bool rest, key, allow_other_keys;
    StrList keys;
} LispLspLambdaShape;

StrView lisp_lsp_lambda_keyword(const void *tree, LispAnalysisNodeAt at, int index);
/** @brief Returns the call shape with owned keyword names. */
LispLspLambdaShape lisp_lsp_lambda_node(const void *tree, LispAnalysisNodeAt at, int index);
/** @brief Parses a lambda list given without its outer parentheses. */
LispLspLambdaShape lisp_lsp_lambda_text(StrView text);
/** @brief Splits a lambda list into owned top-level parameter spellings. */
StrList lisp_lsp_lambda_split(StrView text);

#ifdef __cplusplus
}
#endif
#endif
