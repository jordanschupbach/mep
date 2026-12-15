#ifndef MEP_NIX_LSP_FORMAT_H
#define MEP_NIX_LSP_FORMAT_H

#include "nix_lsp_text.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct NixFormatEdit {
    bool changed;
    NixLspTextRange range;
    Str new_text, error;
} NixFormatEdit;

NixFormatEdit nix_lsp_format_edit(const StrView *lines, size_t count, int width);
void nix_lsp_format_edit_free(NixFormatEdit *edit);

#ifdef __cplusplus
}
#endif
#endif
