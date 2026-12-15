#ifndef MEP_OCAML_LSP_COMPLETION_H
#define MEP_OCAML_LSP_COMPLETION_H

#include "ocaml_lsp_document.h"
#include "ocaml_lsp_loadpath.h"
#include "ocaml_lsp_outline.h"
#include "ocaml_lsp_resolve.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct OcamlCompletion {
    Str label, detail, documentation;
    int kind;
} OcamlCompletion;

typedef struct OcamlCompletions {
    ARRAY(OcamlCompletion) items;
    int start, end;
} OcamlCompletions;

typedef struct OcamlCompletionModel {
    const OcamlResolveScope *scope;
    const OcamlSearchEnv *env;
    const OcamlOutlineModel *outline;
    OcamlOutlineItem (*describe)(OcamlItemRef item);
    OcamlModuleRef twin;
} OcamlCompletionModel;

OcamlCompletions ocaml_lsp_completions(const OcamlDocument *document, const OcamlCompletionModel *model,
                                      int line, int column);
void ocaml_lsp_completions_free(OcamlCompletions *completions);

#ifdef __cplusplus
}
#endif
#endif
