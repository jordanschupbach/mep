#ifndef MEP_VB_LSP_LOOKUP_H
#define MEP_VB_LSP_LOOKUP_H

#include "vb_lsp_decls.h"
#include "vb_lsp_index.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct VbLookupFile {
    VbDeclarations declarations;
    VbDeclIndex index;
    Str path;
} VbLookupFile;

typedef struct VbLookupRef {
    size_t file;
    int index;
} VbLookupRef;

typedef ARRAY(VbLookupRef) VbLookupRefs;

VbLookupFile vb_lookup_file_create(const VbLspSource *source);
void vb_lookup_file_free(VbLookupFile *file);
VbLookupRef vb_lookup_type(const VbLookupFile *const *files, size_t count, StrView type);
VbLookupRefs vb_lookup_members(const VbLookupFile *const *files, size_t count, VbLookupRef type);
bool vb_lookup_qualified_suffix(StrView qualified, StrView name);

#ifdef __cplusplus
}
#endif
#endif
