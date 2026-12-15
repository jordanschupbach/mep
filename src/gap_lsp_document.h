#ifndef MEP_GAP_LSP_DOCUMENT_H
#define MEP_GAP_LSP_DOCUMENT_H

#include "gap_lsp_diagnostics.h"
#include "gap_lsp_format.h"
#include "gap_lsp_hover.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct GapLspDocument GapLspDocument;

typedef struct GapDocumentOptions {
    bool opaque;
    GapContextContains contains;
    const void *context;
} GapDocumentOptions;

/* Copies the input. The optional package context must outlive the document. */
GapLspDocument *gap_document_analyze(StrView text, const GapDocumentOptions *options);
void gap_document_free(GapLspDocument *doc);
void gap_document_diagnostics(const GapLspDocument *doc, GapDiagnosticEmit emit, void *ctx);
void gap_document_complete(const GapLspDocument *doc, int line, int col,
                           void (*emit)(void *ctx, GapNativeCompletion item), void *ctx);
GapNativeHover gap_document_hover(const GapLspDocument *doc, int line, int col);
GapNativeSignature gap_document_signature(const GapLspDocument *doc, int line, int col);
void gap_document_definition(const GapLspDocument *doc, int line, int col, GapRangeEmit emit, void *ctx);
void gap_document_references(const GapLspDocument *doc, int line, int col, GapReferenceEmit emit, void *ctx);
GapNativeRenameTarget gap_document_prepare_rename(const GapLspDocument *doc, int line, int col);
bool gap_document_rename(const GapLspDocument *doc, int line, int col, StrView name,
                         GapRangeEmit emit, void *ctx, Str *error);
void gap_document_symbols(const GapLspDocument *doc, void (*emit)(void *ctx, GapNativeSymbol symbol), void *ctx);
void gap_document_folds(const GapLspDocument *doc, void (*emit)(void *ctx, GapNativeFold fold), void *ctx);
bool gap_document_format(const GapLspDocument *doc, GapLspFormatEdit *edit, Str *error);

#ifdef __cplusplus
}
#endif
#endif
