#ifndef MEP_FISH_LSP_SERVER_H
#define MEP_FISH_LSP_SERVER_H

#include "base/array.h"
#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef ARRAY(StrView) FishServerLines;

FishServerLines fish_server_split_lines(StrView text);
int fish_lsp_run_server(void);

#ifdef __cplusplus
}
#endif
#endif
