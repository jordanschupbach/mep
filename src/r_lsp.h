#ifndef MEP_R_LSP_H
#define MEP_R_LSP_H

#include "r_lsp_completion.h"
#include "r_lsp_cursor.h"
#include "r_lsp_diagnostics.h"
#include "r_lsp_hover.h"
#include "r_lsp_navigation.h"
#include "r_lsp_outline.h"
#include "r_lsp_signature.h"

typedef struct {
    RAst ast;
    RScopeTable scopes;
    RAnalysisDiagnostics diagnostics;
    const StrView *lines;
    size_t count;
} RLspDocument;

// The lines and their storage must outlive the document.
void r_lsp_document_init(RLspDocument *document, const StrView *lines, size_t count, StrView directory,
                         bool check_files);
void r_lsp_document_free(RLspDocument *document);
RDiagnostics r_lsp_document_diagnostics(const RLspDocument *document);

#endif
