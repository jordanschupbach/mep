#ifndef MEP_OBJC_LSP_SERVER_ANALYSIS_H
#define MEP_OBJC_LSP_SERVER_ANALYSIS_H

#include "objc_lsp_transport.h"
#include "objc_lsp_document.h"

void objc_server_query(const ObjcLspDocument *analysis, ObjcServerMethod method,
                       const ObjcServerRequest *request, JsonValue *result, Str *error);

#endif
