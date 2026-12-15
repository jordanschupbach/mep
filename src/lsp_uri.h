#ifndef MEP_LSP_URI_H
#define MEP_LSP_URI_H

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

// Decodes file URIs and copies other URI schemes as written.
Str lsp_uri_to_path(StrView uri);
Str lsp_path_to_uri(StrView path);

// Splits a slash-rooted document path into views borrowed from path.
// Non-rooted paths return empty views, as used for unsaved C documents.
void lsp_document_path_parts(StrView path, StrView *directory, StrView *filename);

#ifdef __cplusplus
}
#endif
#endif
