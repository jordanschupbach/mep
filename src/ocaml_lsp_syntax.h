#ifndef MEP_OCAML_LSP_SYNTAX_H
#define MEP_OCAML_LSP_SYNTAX_H

#include <tree_sitter/api.h>

#include "base/array.h"
#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct OcamlSyntaxDiagnostic {
    TSPoint start, end;
    Str message;
} OcamlSyntaxDiagnostic;

typedef ARRAY(OcamlSyntaxDiagnostic) OcamlSyntaxDiagnostics;

OcamlSyntaxDiagnostics ocaml_lsp_syntax_diagnostics(TSNode root, StrView source,
                                                    const StrView *lines, size_t line_count);
void ocaml_lsp_syntax_diagnostics_free(OcamlSyntaxDiagnostics *diagnostics);

typedef struct OcamlSyntaxFold {
    int start_line, end_line;
    bool comment;
} OcamlSyntaxFold;

typedef ARRAY(OcamlSyntaxFold) OcamlSyntaxFolds;
OcamlSyntaxFolds ocaml_lsp_syntax_folds(TSNode root);

#ifdef __cplusplus
}
#endif
#endif
