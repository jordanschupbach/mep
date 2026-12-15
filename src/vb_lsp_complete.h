#ifndef MEP_VB_LSP_COMPLETE_H
#define MEP_VB_LSP_COMPLETE_H

#include "vb_lsp_resolve.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct VbNativeCompletion {
    Str label, detail, documentation;
    int kind, replace_start, replace_end;
} VbNativeCompletion;

typedef ARRAY(VbNativeCompletion) VbNativeCompletions;

VbNativeCompletions vb_lsp_complete(const VbResolveContext *ctx, int line, int col);
void vb_lsp_completions_free(VbNativeCompletions *items);

#ifdef __cplusplus
}
#endif
#endif
