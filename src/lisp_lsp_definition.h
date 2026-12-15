#ifndef MEP_LISP_LSP_DEFINITION_H
#define MEP_LISP_LSP_DEFINITION_H

#include "lisp_reader_tree.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct LispDocumentDefinition {
    bool found;
    LispReaderRange range;
    Str path;
} LispDocumentDefinition;

/** @brief Resolves a symbol's definition and returns an owned path. Free it with str_free. */
LispDocumentDefinition lisp_lsp_definition(const StrView *lines, size_t count, int line, int col, StrView path);

#ifdef __cplusplus
}
#endif
#endif
