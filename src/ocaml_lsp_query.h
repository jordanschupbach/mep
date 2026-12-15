#ifndef MEP_OCAML_LSP_QUERY_H
#define MEP_OCAML_LSP_QUERY_H

#include "ocaml_lsp_document.h"
#include "ocaml_lsp_loadpath.h"
#include "ocaml_lsp_target.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct OcamlQuery {
    OcamlResolveScope scope;
    OcamlTargetModel target;
    OcamlSearchEnv env;
    ARRAY(StrView) includes;
    ARRAY(OcamlIndexedModule *) pinned;
} OcamlQuery;

// The query borrows the document and pins externally loaded modules until freed.
void ocaml_query_init(OcamlQuery *query, const OcamlDocument *document);
void ocaml_query_free(OcamlQuery *query);
const OcamlOutlineModel *ocaml_index_outline_model(void);

#ifdef __cplusplus
}
#endif
#endif
