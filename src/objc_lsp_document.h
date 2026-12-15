#ifndef MEP_OBJC_LSP_DOCUMENT_H
#define MEP_OBJC_LSP_DOCUMENT_H

#include "objc_lsp_query.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct ObjcLspDocument ObjcLspDocument;

ObjcLspDocument *objc_document_analyze(const StrView *lines, size_t count, StrView path);
ObjcLspDocument *objc_document_analyze_lines(const StrList *lines, StrView path);
void objc_document_free(const ObjcLspDocument *document);
ObjcQuery objc_document_query(const ObjcLspDocument *document);

void objc_document_set_workspace(const StrView *roots, size_t count);
void objc_document_set_workspace_paths(const StrList *roots);
void objc_document_index_file(StrView path);
size_t objc_document_index_size(void);

#ifdef __cplusplus
}
#endif
#endif
