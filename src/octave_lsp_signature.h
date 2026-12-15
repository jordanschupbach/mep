#ifndef MEP_OCTAVE_LSP_SIGNATURE_H
#define MEP_OCTAVE_LSP_SIGNATURE_H

#include "octave_lsp_outline.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct OctaveLspNativeSignature {
    Str label, documentation;
    StrList parameters;
    int active_parameter;
    bool found;
} OctaveLspNativeSignature;

void octave_lsp_signature_at(const OctaveLspOutlineInput *input, const StrView *lines, size_t count,
                              StrView path, int line, int col, OctaveLspNativeSignature *result);
void octave_lsp_signature_free(OctaveLspNativeSignature *result);

#ifdef __cplusplus
}
#endif
#endif
