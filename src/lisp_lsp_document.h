#ifndef MEP_LISP_LSP_DOCUMENT_H
#define MEP_LISP_LSP_DOCUMENT_H

#include "lisp_reader_tree.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum LispDocumentSymbolKind {
    LISP_DOCUMENT_NAMESPACE = 3,
    LISP_DOCUMENT_PACKAGE = 4,
    LISP_DOCUMENT_CLASS = 5,
    LISP_DOCUMENT_METHOD = 6,
    LISP_DOCUMENT_FIELD = 8,
    LISP_DOCUMENT_INTERFACE = 11,
    LISP_DOCUMENT_FUNCTION = 12,
    LISP_DOCUMENT_VARIABLE = 13,
    LISP_DOCUMENT_CONSTANT = 14,
    LISP_DOCUMENT_STRUCT = 23,
    LISP_DOCUMENT_TYPE_PARAMETER = 26,
} LispDocumentSymbolKind;

typedef struct LispDocumentSymbol {
    Str name, detail;
    LispDocumentSymbolKind kind;
    LispReaderRange range, selection;
    int parent;
} LispDocumentSymbol;

typedef ARRAY(LispDocumentSymbol) LispDocumentSymbols;

typedef struct LispDocumentFold {
    int start_line, end_line;
    bool comment;
} LispDocumentFold;

typedef ARRAY(LispDocumentFold) LispDocumentFolds;

typedef struct LispDocumentEdit {
    bool changed;
    LispReaderRange range;
    Str text;
} LispDocumentEdit;

/** @brief Copies a range as source text, joining continuation lines with spaces. */
Str lisp_lsp_source_text(const StrView *lines, size_t count, LispReaderRange range);
LispDocumentSymbols lisp_lsp_document_symbols(const StrView *lines, size_t count);
void lisp_lsp_document_symbols_free(LispDocumentSymbols *symbols);
LispDocumentFolds lisp_lsp_document_folds(const StrView *lines, size_t count);
/** @brief Returns a single whole-line edit with owned replacement text. */
LispDocumentEdit lisp_lsp_document_format(const StrView *lines, size_t count);

#ifdef __cplusplus
}
#endif
#endif
