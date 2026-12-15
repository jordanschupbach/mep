#ifndef MEP_VB_LSP_PRESENTATION_H
#define MEP_VB_LSP_PRESENTATION_H

#include "vb_lsp_lookup.h"

#ifdef __cplusplus
extern "C" {
#endif

Str vb_lsp_doc_for(const VbLookupFile *const *files, size_t count, StrView name);
Str vb_lsp_declaration_markdown(const VbDeclaration *decl);
int vb_lsp_symbol_kind(VbDeclKind kind);

#ifdef __cplusplus
}
#endif
#endif
