#ifndef MEP_VB_LSP_REFS_H
#define MEP_VB_LSP_REFS_H

#include "vb_lsp_resolve.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct VbNativeReference {
    VbDeclRange range;
    bool is_definition, escaped;
} VbNativeReference;

typedef ARRAY(VbNativeReference) VbNativeReferences;

typedef struct VbNativeRenameTarget {
    VbDeclRange range;
    StrView placeholder;
    bool found;
} VbNativeRenameTarget;

/* Reference lists are owned by the caller and released with array_free. */
VbNativeReferences vb_lsp_references(const VbResolveContext *ctx, int line, int col);
/* The placeholder borrows the document token. */
VbNativeRenameTarget vb_lsp_prepare_rename(VbLspSource *source, int line, int col);
bool vb_lsp_validate_rename(StrView name, Str *error);
Str vb_lsp_rename_text(StrView name, bool escaped);

#ifdef __cplusplus
}
#endif
#endif
