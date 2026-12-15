#ifndef MEP_PYTHON_LSP_INTERPRETER_H
#define MEP_PYTHON_LSP_INTERPRETER_H

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

Str python_lsp_find_interpreter(StrView configured, StrView directory);
Str python_lsp_run_introspection(const char *python, const char *script, const char *directory, const char *name);

#ifdef __cplusplus
}
#endif
#endif
