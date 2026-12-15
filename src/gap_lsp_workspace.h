#ifndef MEP_GAP_LSP_WORKSPACE_H
#define MEP_GAP_LSP_WORKSPACE_H

#include "gap_lsp_document.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct GapWorkspace GapWorkspace;
typedef struct GapPackageContext GapPackageContext;

GapWorkspace *gap_workspace_new(void);
void gap_workspace_free(GapWorkspace *workspace);
GapPackageContext *gap_workspace_context(GapWorkspace *workspace, StrView path);
void gap_package_context_free(GapPackageContext *context);
GapDocumentOptions gap_package_options(const GapPackageContext *context);
Str gap_workspace_path_of_uri(StrView uri);
Str gap_document_normalize_lines(StrView text);

#ifdef __cplusplus
}
#endif
#endif
