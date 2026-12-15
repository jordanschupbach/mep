#ifndef MEP_OCTAVE_LSP_TYPES_H
#define MEP_OCTAVE_LSP_TYPES_H

#include "octave_lsp_docs.h"

#ifdef __cplusplus
extern "C" {
#endif

void octave_lsp_member_at(const OctaveLspOutlineInput *input, StrView path, int tok, bool *instance_call,
                          OctaveLspNativeDoc *result);
void octave_lsp_members_of(const OctaveLspOutlineInput *input, StrView path, int line, StrView receiver,
                           OctaveLspClassItems *items);
void octave_lsp_variable_class(const OctaveLspOutlineInput *input, StrView path, int tok, Str *type);

#ifdef __cplusplus
}
#endif
#endif
