#ifndef MEP_OCTAVE_LSP_FORMAT_H
#define MEP_OCTAVE_LSP_FORMAT_H

#include "octave_lsp_ranges.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct OctaveLspNativeEdit {
    OctaveLspRange range;
    Str replacement;
    bool changed;
} OctaveLspNativeEdit;

/** Produces at most one edit over the changed lines. The caller owns replacement and error. */
bool octave_lsp_format(const StrView *lines, size_t count, int width, OctaveLspNativeEdit *edit, Str *error);

#ifdef __cplusplus
}
#endif
#endif
