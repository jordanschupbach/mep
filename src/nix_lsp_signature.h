#ifndef MEP_NIX_LSP_SIGNATURE_H
#define MEP_NIX_LSP_SIGNATURE_H

#include "nix_lsp_navigation.h"
#include "nix_lsp_text.h"
#include "nix_parse.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct NixSignature {
    bool found;
    int active_param;
    Str label;
    StrList params;
    Str documentation;
    const NixLspBuiltin *builtin;
} NixSignature;

Str nix_lsp_doc_comment(NixLspText text, const NixParseResult *parse, int start);
Str nix_lsp_builtin_signature(const NixLspBuiltin *builtin);
NixSignature nix_lsp_signature_at(NixLspText text, const NixParseResult *parse, const NixLspIndex *index, int offset);
void nix_lsp_signature_free(NixSignature *signature);

#ifdef __cplusplus
}
#endif
#endif
