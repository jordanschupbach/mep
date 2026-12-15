#ifndef MEP_MAXIMA_LSP_SIGNATURE_H
#define MEP_MAXIMA_LSP_SIGNATURE_H

#include "base/array.h"
#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct MxLspSignature {
    Str label, documentation;
    ARRAY(StrView) params, alternatives;
    int active_param;
    bool found;
} MxLspSignature;

// Parameter views borrow from label. Alternative views refer to the manual.
MxLspSignature mx_lsp_signature_help(const StrView *lines, size_t count, int line, int col);
void mx_lsp_signature_free(MxLspSignature *signature);

#ifdef __cplusplus
}
#endif
#endif
