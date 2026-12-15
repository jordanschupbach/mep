#ifndef MEP_OCTAVE_LSP_QUERIES_H
#define MEP_OCTAVE_LSP_QUERIES_H

#include "octave_lsp_outline.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct OctaveLspNativeCompletion {
    Str label, detail;
    int kind;
    int replace_start, replace_end;
} OctaveLspNativeCompletion;

typedef ARRAY(OctaveLspNativeCompletion) OctaveLspCompletionList;

typedef struct OctaveLspNativeHover {
    Str text;
    OctaveLspRange range;
    bool found;
} OctaveLspNativeHover;

void octave_lsp_completions(const OctaveLspOutlineInput *input, const StrView *lines, size_t count,
                             StrView path, int line, int col, OctaveLspCompletionList *out);
void octave_lsp_completions_free(OctaveLspCompletionList *out);
void octave_lsp_hover(const OctaveLspOutlineInput *input, const StrView *lines, size_t count,
                      StrView path, int line, int col, OctaveLspNativeHover *out);

#ifdef __cplusplus
}
#endif
#endif
