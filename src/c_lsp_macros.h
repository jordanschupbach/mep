#ifndef MEP_C_LSP_MACROS_H
#define MEP_C_LSP_MACROS_H

#include "base/map.h"
#include "c_ast_frontend.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct CLspMacro {
    CPos position;
    bool function_like;
    Str body;
    StrList parameters;
} CLspMacro;

Str c_lsp_render_macro(StrView name, bool function_like, const StrList *parameters, StrView body);
const CAstDirective *c_lsp_last_macro(const CAstFrontend *frontend, StrView name);
void c_lsp_macros_init(StrMap *macros);
void c_lsp_macros_collect(StrMap *macros, const CAstFrontend *frontend, bool overwrite);
void c_lsp_macros_free(StrMap *macros);
// Records identifiers in untaken branches, directives, and macro bodies.
StrMap c_lsp_unanalyzed_names(const CAstFrontend *frontend);

#ifdef __cplusplus
}
#endif
#endif
