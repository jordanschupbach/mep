#ifndef MEP_PROLOG_LSP_SIGNATURE_H
#define MEP_PROLOG_LSP_SIGNATURE_H

#include "prolog_lsp_resolve.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    Str label, documentation;
    PrologParameters params;
} PrologSignature;

typedef struct {
    ARRAY(PrologSignature) signatures;
    int active_signature, active_parameter;
} PrologSignatures;

PrologSignatures prolog_lsp_signature_at(const PrologLspDocument *doc, int line, int col,
                                         PrologModuleLoader load_module);
void prolog_lsp_signatures_free(PrologSignatures *help);

#ifdef __cplusplus
}
#endif
#endif
