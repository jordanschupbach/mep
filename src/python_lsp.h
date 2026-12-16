#ifndef MEP_PYTHON_LSP_H
#define MEP_PYTHON_LSP_H

#include "python_ast_native.h"
#include "python_lsp_analysis.h"
#include "python_lsp_completion.h"
#include "python_lsp_definition.h"
#include "python_lsp_diagnostics.h"
#include "python_lsp_folds.h"
#include "python_lsp_hover.h"
#include "python_lsp_import.h"
#include "python_lsp_refs.h"
#include "python_lsp_semantic.h"
#include "python_lsp_signature.h"
#include "python_lsp_symbols.h"

typedef struct {
    PythonLspSource source;
    PythonParseResult parse;
    PythonLspAnalysis analysis;
} PythonLspDocument;

// Source lines must outlive the document. The document owns its parse and analysis.
void python_lsp_document_init(PythonLspDocument *document, PythonLspSource source);
void python_lsp_document_free(PythonLspDocument *document);

#endif  // MEP_PYTHON_LSP_H
