#ifndef MEP_PROLOG_LSP_BUILTIN_INDEX_H
#define MEP_PROLOG_LSP_BUILTIN_INDEX_H

#include "base/str.h"
#include "prolog_lsp_builtins.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    const PrologBuiltin *const *items;
    size_t len;
} PrologBuiltinList;

int prolog_lsp_builtin_arity(const PrologBuiltin *builtin);
Str prolog_lsp_builtin_markdown(const PrologBuiltin *builtin);
PrologBuiltinList prolog_lsp_builtins_by_key(StrView key);
PrologBuiltinList prolog_lsp_builtins_by_name(StrView name);
PrologBuiltinList prolog_lsp_builtins_by_module(StrView module);
size_t prolog_lsp_builtin_module_count(void);
StrView prolog_lsp_builtin_module_at(size_t index);
StrView prolog_lsp_builtin_library_module(StrView library);

#ifdef __cplusplus
}
#endif
#endif
