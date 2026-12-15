#ifndef MEP_PROLOG_LSP_SWIPL_H
#define MEP_PROLOG_LSP_SWIPL_H

#include "prolog_lsp_diagnostics.h"
#include "prolog_lsp_document.h"

#ifdef __cplusplus
extern "C" {
#endif

StrView prolog_lsp_swipl_library(void);
const PrologFile *prolog_lsp_swipl_module(StrView module);
void prolog_lsp_swipl_library_names(StrList *names);
PrologDiagnostics prolog_lsp_swipl_lint(const StrView *lines, size_t count, bool *ran);
PrologDiagnostics prolog_lsp_all_diagnostics(const PrologLspDocument *doc);

#ifdef __cplusplus
}
#endif
#endif
