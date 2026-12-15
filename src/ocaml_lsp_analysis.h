#ifndef MEP_OCAML_LSP_ANALYSIS_H
#define MEP_OCAML_LSP_ANALYSIS_H

#include "ocaml_lsp_call.h"
#include "ocaml_lsp_completion.h"
#include "ocaml_lsp_diagnostics.h"
#include "ocaml_lsp_edits.h"
#include "ocaml_lsp_navigation.h"
#include "ocaml_lsp_syntax.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct OcamlHover {
    OcamlNavigationRange range;
    Str text;
} OcamlHover;

typedef struct OcamlRenameTarget {
    OcamlNavigationRange range;
    StrView placeholder;  // borrows the document
    bool found;
} OcamlRenameTarget;

typedef struct OcamlSymbol {
    StrView name, detail;
    OcamlNavigationRange range, selection;
    int kind, parent;
} OcamlSymbol;

typedef ARRAY(OcamlSymbol) OcamlSymbols;

OcamlDocument *ocaml_analysis_open(const StrView *lines, size_t count, StrView path);
// Splits a text document at LF and strips CR at line endings.
OcamlDocument *ocaml_analysis_open_text(StrView text, StrView path);
void ocaml_analysis_close(OcamlDocument *document);
OcamlDiagnostics ocaml_analysis_diagnostics(const OcamlDocument *document);
OcamlCompletions ocaml_analysis_completions(const OcamlDocument *document, int line, int column);
OcamlHover ocaml_analysis_hover(const OcamlDocument *document, int line, int column);
OcamlSignatureHelp ocaml_analysis_signature(const OcamlDocument *document, int line, int column);
OcamlLocation ocaml_analysis_locate(const OcamlDocument *document, int line, int column, bool declaration);
OcamlReferences ocaml_analysis_references(const OcamlDocument *document, int line, int column);
OcamlRenameTarget ocaml_analysis_prepare_rename(const OcamlDocument *document, int line, int column);
OcamlEdits ocaml_analysis_rename(const OcamlDocument *document, int line, int column, StrView name);
Str ocaml_analysis_documentation(const OcamlDocument *document, StrView name);

// Free the arrays with array_free. Symbol text borrows the document.
OcamlSymbols ocaml_analysis_symbols(const OcamlDocument *document);
OcamlSyntaxFolds ocaml_analysis_folds(const OcamlDocument *document);

#ifdef __cplusplus
}
#endif
#endif
