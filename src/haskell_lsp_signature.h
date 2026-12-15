#ifndef MEP_HASKELL_LSP_SIGNATURE_H
#define MEP_HASKELL_LSP_SIGNATURE_H

#include "haskell_lsp_lookup.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct HaskellSignatureParam {
    int start, end;
    Str doc;
} HaskellSignatureParam;

typedef struct HaskellSignatureHelp {
    Str label, documentation;
    ARRAY(HaskellSignatureParam) params;
    int active_param;
} HaskellSignatureHelp;

HaskellSignatureHelp haskell_signature_at(HaskellLookup lookup, HaskellExtractInput input, int line, int col);
void haskell_signature_help_free(HaskellSignatureHelp *help);

#ifdef __cplusplus
}
#endif
#endif
