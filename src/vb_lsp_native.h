#ifndef MEP_VB_LSP_NATIVE_H
#define MEP_VB_LSP_NATIVE_H

#include "vb_lsp_lookup.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct VbNativeDocument {
    VbLspSource *source;
    VbLookupFile file;
    Str path;
} VbNativeDocument;

typedef ARRAY(const VbLookupFile *) VbNativeFiles;

VbNativeDocument *vb_lsp_analyze(const StrView *lines, size_t count, StrView path);
void vb_lsp_document_free(VbNativeDocument *doc);
void vb_lsp_set_workspace(const StrView *roots, size_t count);
void vb_lsp_index_file(StrView path);
size_t vb_lsp_index_size(void);
/* The array is owned by the caller. Files remain valid until the document or index changes. */
VbNativeFiles vb_lsp_files(const VbNativeDocument *doc);

#ifdef __cplusplus
}
#endif
#endif
