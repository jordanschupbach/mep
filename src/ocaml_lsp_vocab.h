#ifndef MEP_OCAML_LSP_VOCAB_H
#define MEP_OCAML_LSP_VOCAB_H

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

const char *const *ocaml_lsp_keywords(size_t *count);
bool ocaml_lsp_is_keyword(StrView word);
// Returns borrowed, NUL-terminated .mli source, or NULL if the module has no fallback.
const char *ocaml_lsp_fallback_module(StrView name);

#ifdef __cplusplus
}
#endif
#endif
