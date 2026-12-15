#ifndef MEP_FORTRAN_LSP_WORKSPACE_H
#define MEP_FORTRAN_LSP_WORKSPACE_H

#include "fortran_lsp_document.h"
#include "fortran_lsp_module_index.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct FortranWorkspaceDocument FortranWorkspaceDocument;

FortranIndex *fortran_workspace_new(void);
FortranWorkspaceDocument *fortran_workspace_analyze(FortranIndex *index, const StrList *lines, StrView path);
/* Returns an owned handle, or NULL if the module could not be resolved. */
FortranWorkspaceDocument *fortran_workspace_find(FortranIndex *index, StrView module, StrView from_path);
void fortran_workspace_open(FortranIndex *index, StrView path, FortranWorkspaceDocument *document);
const FortranLspDocument *fortran_workspace_document(const FortranWorkspaceDocument *handle);
void fortran_workspace_release(FortranWorkspaceDocument *handle);

#ifdef __cplusplus
}
#endif
#endif
