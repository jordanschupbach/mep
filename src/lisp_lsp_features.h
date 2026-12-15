#ifndef MEP_LISP_LSP_FEATURES_H
#define MEP_LISP_LSP_FEATURES_H

#include "lisp_lsp_analysis_node.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum LispFeatureState {
    LISP_FEATURE_ACTIVE,
    LISP_FEATURE_OTHER,
    LISP_FEATURE_DEAD,
} LispFeatureState;

/** @brief Classifies the expression of a reader feature conditional. */
LispFeatureState lisp_lsp_feature_state(const void *tree, LispAnalysisNodeAt at, int expression, bool negated);

#ifdef __cplusplus
}
#endif
#endif
