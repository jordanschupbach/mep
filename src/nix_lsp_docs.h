#ifndef MEP_NIX_LSP_DOCS_H
#define MEP_NIX_LSP_DOCS_H

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

// Loads Nix's builtin documentation on the first call in the server session.
void nix_lsp_docs_load(void);
StrView nix_lsp_docs_get(StrView name);
void nix_lsp_docs_free(void);

#ifdef __cplusplus
}
#endif
#endif
