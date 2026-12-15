#ifndef MEP_OBJC_LSP_SERVER_RESPONSES_H
#define MEP_OBJC_LSP_SERVER_RESPONSES_H

#include "json.h"
#include "objc_lsp_navigation.h"

#ifdef __cplusplus
extern "C" {
#endif

void objc_server_write_range(JsonValue *value, ObjcNavRange range);
void objc_server_edit(JsonValue *edits, ObjcNavRange range, StrView text);

#ifdef __cplusplus
}
#endif
#endif
