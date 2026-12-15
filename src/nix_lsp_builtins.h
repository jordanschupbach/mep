#ifndef MEP_NIX_LSP_BUILTINS_H
#define MEP_NIX_LSP_BUILTINS_H

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct NixLspBuiltin {
    const char *name;
    const char *args;          // space-separated argument names, or empty for values
    const char *kind;
    bool bare;                 // in scope at the top level as name
    bool dunder;               // in scope at the top level as __name
    bool member;               // an attribute of builtins
    const char *experimental;  // the experimental feature it needs, or empty
    bool impure;
} NixLspBuiltin;

const NixLspBuiltin *nix_lsp_builtin_table(size_t *count);
const NixLspBuiltin *nix_lsp_find_builtin(StrView name);

#ifdef __cplusplus
}
#endif
#endif
