#ifndef MEP_CSHARP_LSP_PROJECT_H
#define MEP_CSHARP_LSP_PROJECT_H

#include "csharp_lsp_document.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct CsLspProject CsLspProject;

typedef struct {
    StrView path;
    const CsLspSourceRows* declarations;
} CsLspProjectFile;

CsLspProject* cs_lsp_project_store_create(void);
void cs_lsp_project_store_free(CsLspProject* project);
void cs_lsp_project_store_update(CsLspProject* project, StrView path, const CsParsedTree* tree);
size_t cs_lsp_project_store_count(const CsLspProject* project);
size_t cs_lsp_project_store_version(const CsLspProject* project);
CsLspProjectFile cs_lsp_project_store_file(const CsLspProject* project, size_t index);

#ifdef __cplusplus
}
#endif
#endif
