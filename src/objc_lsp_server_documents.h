#ifndef MEP_OBJC_LSP_SERVER_DOCUMENTS_H
#define MEP_OBJC_LSP_SERVER_DOCUMENTS_H

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

Str objc_server_uri_to_path(StrView uri);
Str objc_server_path_to_uri(StrView path);
StrList objc_server_split_lines(StrView text);

#ifdef __cplusplus
}
#endif
#endif
