#ifndef MEP_CSHARP_LSP_DOCUMENT_H
#define MEP_CSHARP_LSP_DOCUMENT_H

#include "csharp_lsp_scope.h"
#include "csharp_parse_driver.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Run either analysis or both. Pass initialized empty outputs or NULL. */
void cs_lsp_analyze_tree(const CsParsedTree* tree, CsLspBindings* bindings, CsLspSourceRows* declarations);

#ifdef __cplusplus
}
#endif

#endif
