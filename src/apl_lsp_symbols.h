#ifndef MEP_APL_LSP_SYMBOLS_H
#define MEP_APL_LSP_SYMBOLS_H

#include "apl_lsp_resolve.h"
#include "base/array.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum AplOutlineKind {
    APL_OUTLINE_NAMESPACE = 3, APL_OUTLINE_CLASS = 5, APL_OUTLINE_FUNCTION = 12,
    APL_OUTLINE_VARIABLE = 13, APL_OUTLINE_OPERATOR = 25,
} AplOutlineKind;

typedef struct AplOutlineEntry {
    size_t definition;
    AplOutlineKind kind;
    StrView name, detail;
    int parent;
} AplOutlineEntry;

typedef ARRAY(AplOutlineEntry) AplOutline;

/** @brief Projects a document's definitions into symbols, remapping parent indices. */
AplOutline apl_lsp_outline(const AplResolveDocument *doc);
void apl_lsp_outline_free(AplOutline *outline);

#ifdef __cplusplus
}
#endif
#endif
