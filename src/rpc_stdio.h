#ifndef MEP_RPC_STDIO_H
#define MEP_RPC_STDIO_H

#include "rpc_framing.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef bool (*RpcStdioRunningFn)(void *context);

void rpc_stdio_set_binary(void);
void rpc_stdio_run(void *context, RpcStdioRunningFn running, RpcMessageFn on_message);
void rpc_stdio_send(StrView body);

#ifdef __cplusplus
}
#endif
#endif
