#ifndef MEP_LISP_LSP_ANALYSIS_NODE_H
#define MEP_LISP_LSP_ANALYSIS_NODE_H

#include "lisp_reader_tree.h"

/** @brief Borrowed syntax fields used by the analysis during the reader transition. */
typedef struct LispAnalysisNode {
    LispReaderNodeKind kind;
    StrView name;
    const int *children;
    size_t count;
    bool dotted;
} LispAnalysisNode;

typedef LispAnalysisNode (*LispAnalysisNodeAt)(const void *tree, int index);

#ifdef __cplusplus
extern "C" {
#endif
LispAnalysisNode lisp_lsp_analysis_reader_node(const void *tree, int index);
#ifdef __cplusplus
}
#endif

#endif
