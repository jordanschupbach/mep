#ifndef MEP_LISP_LSP_HOVER_H
#define MEP_LISP_LSP_HOVER_H

#include "lisp_lsp_binding.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct LispDocumentHover {
    LispReaderRange range;
    Str text;
    bool found, markdown;
} LispDocumentHover;

/** @brief Explains the symbol at a byte position. Release its text with str_free. */
LispDocumentHover lisp_lsp_hover(const StrView *lines, size_t count, int line, int col, StrView path);
/** @brief Returns an owned display name for the binding's kind. */
Str lisp_lsp_binding_title(const LispBinding *binding);
/** @brief Returns an owned, whitespace-collapsed first paragraph. */
Str lisp_lsp_first_paragraph(StrView doc);

#ifdef __cplusplus
}
#endif
#endif
