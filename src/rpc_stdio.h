#ifndef MEP_RPC_STDIO_H
#define MEP_RPC_STDIO_H

#include "rpc_framing.h"

typedef bool (*RpcStdioRunningFn)(void *context);

void rpc_stdio_set_binary(void);
void rpc_stdio_run(void *context, RpcStdioRunningFn running, RpcMessageFn on_message);
void rpc_stdio_send(StrView body);

#endif
