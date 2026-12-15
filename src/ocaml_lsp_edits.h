#ifndef MEP_OCAML_LSP_EDITS_H
#define MEP_OCAML_LSP_EDITS_H

#include "base/array.h"
#include "base/str.h"
#include "ocaml_lsp_bindings.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct OcamlEdit {
    int line, col, end_line, end_col;
    Str text;
} OcamlEdit;

typedef struct OcamlEdits {
    ARRAY(OcamlEdit) edits;
    Str error;
} OcamlEdits;

OcamlEdits ocaml_lsp_format_edits(const StrView *lines, size_t count, int width);
OcamlEdits ocaml_lsp_format_range_edits(const StrView *lines, size_t count, int first, int last, int width);
OcamlEdits ocaml_lsp_rename_edits(const OcamlLocalAnalysis *analysis,
                                       const OcamlLocalBinding *binding, StrView name);
void ocaml_lsp_edits_free(OcamlEdits *result);

#ifdef __cplusplus
}
#endif
#endif
