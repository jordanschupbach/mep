#ifndef MEP_FORTRAN_LSP_WIRE_RESULTS_H
#define MEP_FORTRAN_LSP_WIRE_RESULTS_H

#include "fortran_lsp_server_bridge.h"
#include "fortran_lsp_document.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct FortranWireRange {
    int line, col, end_line, end_col;
} FortranWireRange;

JsonValue fortran_wire_document_symbols(const FortranLspDocument *doc);
JsonValue fortran_wire_document_folds(const FortranLspDocument *doc);
JsonValue fortran_wire_navigation(FortranLspRequest kind, const FortranLspRequestParams *params,
                                  const FortranLspDocument *doc, Str *error);
void fortran_wire_diagnostic(JsonValue *array, FortranWireRange range, int severity,
                            StrView code, StrView message, bool unnecessary, bool deprecated);
void fortran_wire_edit(JsonValue *array, FortranWireRange range, StrView text);
JsonValue fortran_wire_rename(StrView uri, JsonValue edits);
JsonValue fortran_wire_document_completion(const FortranLspDocument *doc, int line, int col);
JsonValue fortran_wire_document_hover(const FortranLspDocument *doc, int line, int col);
JsonValue fortran_wire_prepare_rename(FortranWireRange range, StrView placeholder);
void fortran_wire_fold(JsonValue *array, int first, int last, StrView kind);
void fortran_wire_location(JsonValue *array, StrView uri, FortranWireRange range);
void fortran_wire_highlight(JsonValue *array, FortranWireRange range, bool definition);
JsonValue fortran_wire_document_signature(const FortranLspDocument *doc, int line, int col);

#ifdef __cplusplus
}
#endif

#endif
