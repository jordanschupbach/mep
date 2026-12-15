#ifndef MEP_LISP_LSP_SIGNATURE_H
#define MEP_LISP_LSP_SIGNATURE_H

#include "lisp_lsp_binding.h"
#include "lisp_lsp_library_query.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct LispSignatureParams {
    StrList params;
    int active;
} LispSignatureParams;

typedef struct LispOperatorSignature {
    bool found;
    Str lambda, documentation;
} LispOperatorSignature;

typedef struct LispDocumentSignature {
    bool found;
    Str label, documentation;
    LispSignatureParams parameters;
} LispDocumentSignature;

/** @brief Looks up an operator's lambda list and documentation. Free both strings with str_free. */
LispOperatorSignature lisp_lsp_operator_signature(const LispReaderTree *tree, const LispBindingIndex *index,
                                                 const LispLibView *view, const LispLibraryRefs *refs,
                                                 int node, int arg_count);
/** @brief Returns signature help at a byte position. Release with lisp_lsp_signature_free. */
LispDocumentSignature lisp_lsp_signature(const StrView *lines, size_t count, int line, int col, StrView path);
void lisp_lsp_signature_free(LispDocumentSignature *signature);

/** @brief Finds the operator of the innermost call, or -1. */
int lisp_lsp_enclosing_operator(const LispReaderTree *tree, int line, int col, int *list);
/** @brief Counts the arguments of a valid list node whose start precedes the byte position. */
int lisp_lsp_typed_arguments(const LispReaderTree *tree, int list, int line, int col);
/** @brief Returns owned parameter labels and the active parameter for a valid list node. Release labels with strlist_free. */
LispSignatureParams lisp_lsp_signature_params(const LispReaderTree *tree, int list, int line, int col, StrView lambda);

#ifdef __cplusplus
}
#endif
#endif
