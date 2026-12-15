#ifndef MEP_APL_LSP_RESOLVE_H
#define MEP_APL_LSP_RESOLVE_H

#include "apl_lsp_docs.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct AplResolveDefinition {
    AplDefinitionKind kind;
    StrView name, qualified, header;
    int line, col, end_line, end_col;
    int parent;
} AplResolveDefinition;

typedef struct AplResolveDocument {
    const AplResolveDefinition *definitions;
    size_t count;
    StrView path;
    const void *owner;
} AplResolveDocument;

/** @brief Finds the innermost enclosing function, or -1. Ranges include their endpoints. */
int apl_lsp_enclosing_function(const AplResolveDocument *doc, int line, int col, bool tradfn_only);

StrView apl_lsp_strip_root(StrView name);

typedef void (*AplResolveVisit)(const AplResolveDocument *doc, size_t definition, void *context);
/** @brief Visits definitions in resolution order. Document and workspace views are borrowed. */
void apl_lsp_resolve(const AplResolveDocument *doc, const AplResolveDocument *const *workspace, size_t count,
                     StrView raw_name, int line, int col, AplResolveVisit visit, void *context);

#ifdef __cplusplus
}
#endif
#endif
