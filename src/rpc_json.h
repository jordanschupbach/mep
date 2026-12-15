#ifndef MEP_RPC_JSON_H
#define MEP_RPC_JSON_H

#include "json.h"

#ifdef __cplusplus
extern "C" {
#endif

// The method, id and params borrow the parsed message for the callback.
// A missing id is NULL. An explicitly null id still points to a JSON value.
typedef void (*RpcJsonMessageFn)(void *context, StrView method, const JsonValue *id, const JsonValue *params);
void rpc_json_receive(StrView body, void *context, RpcJsonMessageFn handle);

// Replies copy the request id. Reply and notify take ownership of their payload.
void rpc_json_reply(const JsonValue *id, JsonValue result);
void rpc_json_reply_error(const JsonValue *id, int code, StrView message);
void rpc_json_notify(StrView method, JsonValue params);

#ifdef __cplusplus
}
#endif
#endif
