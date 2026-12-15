#ifndef MEP_FORTRAN_LSP_INDEXES_H
#define MEP_FORTRAN_LSP_INDEXES_H

#include "base/map.h"
#include "fortran_lsp_lint.h"
#include "fortran_lsp_outline.h"
#include "fortran_lsp_resolve.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct FortranLspIndexes {
    IntMap components;
    IntMap trailing_docs;
    ARRAY(FortranOutlineMemberGroup) groups;
    ARRAY(FortranLintRef) references;
} FortranLspIndexes;

void fortran_lsp_indexes_init(FortranLspIndexes *indexes);
void fortran_lsp_indexes_free(FortranLspIndexes *indexes);
void fortran_lsp_add_component(FortranLspIndexes *indexes, int owner, int symbol);
FortranResolveComponents fortran_lsp_components(const FortranLspIndexes *indexes, int owner);
void fortran_lsp_seal_components(FortranLspIndexes *indexes);
/* Reference names borrow the parser records for the analyzed document's lifetime. */
void fortran_lsp_add_reference(FortranLspIndexes *indexes, int stmt, const FortranResolveRef *ref, int symbol);
void fortran_lsp_set_trailing_doc(FortranLspIndexes *indexes, int line, StrView text);
bool fortran_lsp_get_trailing_doc(const FortranLspIndexes *indexes, int line, StrView *text);

#ifdef __cplusplus
}
#endif
#endif
