#ifndef MEP_FISH_LSP_DOCUMENT_H
#define MEP_FISH_LSP_DOCUMENT_H

#include "fish_lsp_index.h"
#include "fish_lsp_source.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct FishLspDocument FishLspDocument;

typedef struct FishLspDocumentRange {
    int line, col, end_line, end_col;
} FishLspDocumentRange;

typedef struct FishLspNativeDiagnostic {
    FishLspDocumentRange range;
    StrView code;
    Str message;
    int severity;
    bool unnecessary;
} FishLspNativeDiagnostic;

FishLspDocument *fish_lsp_analyze(const StrView *lines, size_t count);
void fish_lsp_document_free(FishLspDocument *doc);

const StrView *fish_lsp_document_lines(const FishLspDocument *doc, size_t *count);
FishLspSourceView fish_lsp_document_source(const FishLspDocument *doc);
const FishLspIndex *fish_lsp_document_index(const FishLspDocument *doc);
const FishParseTree *fish_lsp_document_tree(const FishLspDocument *doc);
const FishLspNativeDiagnostic *fish_lsp_document_diagnostics(const FishLspDocument *doc, size_t *count);

size_t fish_lsp_document_offset(const FishLspDocument *doc, int line, int col);
FishLspDocumentRange fish_lsp_document_range(const FishLspDocument *doc, FishCheckRange range);

#ifdef __cplusplus
}
#endif
#endif
