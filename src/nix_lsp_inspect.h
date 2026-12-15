#ifndef MEP_NIX_LSP_INSPECT_H
#define MEP_NIX_LSP_INSPECT_H

#include "nix_lsp_signature.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum NixCompletionKind {
    NIX_COMPLETION_FUNCTION = 3,
    NIX_COMPLETION_FIELD = 5,
    NIX_COMPLETION_VARIABLE = 6,
    NIX_COMPLETION_MODULE = 9,
    NIX_COMPLETION_KEYWORD = 14,
    NIX_COMPLETION_CONSTANT = 21,
} NixCompletionKind;

typedef struct NixCompletion {
    StrView label, detail;
    NixCompletionKind kind;
    int replace_start, replace_end;
    const NixLspBuiltin *builtin;
} NixCompletion;

// Views in each completion are valid for the duration of the callback.
typedef void (*NixCompletionVisitor)(NixCompletion item, void *context);

typedef struct NixHover {
    bool found;
    NixLspTextRange range;
    Str markdown;
    const NixLspBuiltin *builtin;
} NixHover;

void nix_lsp_completions(NixLspText text, const NixParseResult *parse, const NixLspIndex *index,
                         int line, int col, NixCompletionVisitor visitor, void *context);
// Caller owns the returned markdown. The optional builtin identifies external documentation.
NixHover nix_lsp_hover(NixLspText text, const NixParseResult *parse, const NixLspIndex *index, int offset);

#ifdef __cplusplus
}
#endif
#endif
