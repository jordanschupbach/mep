#ifndef MEP_PROLOG_LSP_HELP_H
#define MEP_PROLOG_LSP_HELP_H

#include "prolog_lsp_builtin_index.h"
#include "prolog_lsp_resolve.h"
#include "prolog_lsp_text.h"

#ifdef __cplusplus
extern "C" {
#endif

Str prolog_lsp_resolved_help(const PrologResolved *resolved, size_t limit);
Str prolog_lsp_module_help(const PrologLspDocument *doc, StrView module);
Str prolog_lsp_documentation(const PrologLspDocument *doc, StrView query, PrologModuleLoader load_module);

#ifdef __cplusplus
}
#endif
#endif
