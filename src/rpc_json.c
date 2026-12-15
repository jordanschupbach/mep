#include "rpc_json.h"

#include "rpc_stdio.h"

void rpc_json_receive(StrView body, void *context, RpcJsonMessageFn handle) {
    JsonValue message = {0};
    if (!json_parse(body, &message)) return;
    const JsonValue *method = json_object_get(&message, SV_LIT("method"));
    const StrView name = method && method->type == JSON_STRING ? str_view(&method->string) : (StrView){0};
    handle(context, name, json_object_get(&message, SV_LIT("id")), json_object_get(&message, SV_LIT("params")));
    json_free(&message);
}

static JsonValue envelope(void) {
    JsonValue message = {0};
    json_set_string(json_object_set(&message, SV_LIT("jsonrpc")), SV_LIT("2.0"));
    return message;
}

static void send(JsonValue *message) {
    Str body = {0};
    json_dump(&body, message);
    rpc_stdio_send(str_view(&body));
    str_free(&body);
    json_free(message);
}

static void append_id(JsonValue *message, const JsonValue *id) {
    JsonValue *slot = json_object_set(message, SV_LIT("id"));
    if (id) json_copy(slot, id);
}

void rpc_json_reply(const JsonValue *id, JsonValue result) {
    JsonValue message = envelope();
    append_id(&message, id);
    *json_object_set(&message, SV_LIT("result")) = result;
    send(&message);
}

void rpc_json_reply_error(const JsonValue *id, int code, StrView text) {
    JsonValue message = envelope();
    append_id(&message, id);
    JsonValue *error = json_object_set(&message, SV_LIT("error"));
    json_set_number(json_object_set(error, SV_LIT("code")), code);
    json_set_string(json_object_set(error, SV_LIT("message")), text);
    send(&message);
}

void rpc_json_notify(StrView method, JsonValue params) {
    JsonValue message = envelope();
    json_set_string(json_object_set(&message, SV_LIT("method")), method);
    *json_object_set(&message, SV_LIT("params")) = params;
    send(&message);
}
