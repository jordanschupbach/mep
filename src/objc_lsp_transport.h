#ifndef MEP_OBJC_LSP_TRANSPORT_H
#define MEP_OBJC_LSP_TRANSPORT_H

#include "json.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum ObjcCliMode {
    OBJC_CLI_LINT, OBJC_CLI_DOC, OBJC_CLI_OUTLINE, OBJC_CLI_FORMAT, OBJC_CLI_RUN, OBJC_CLI_RUN_COMMAND,
} ObjcCliMode;

typedef struct ObjcServer ObjcServer;

ObjcServer *objc_server_create(void);
void objc_server_free(ObjcServer *server);
typedef enum ObjcServerMethod {
    OBJC_SERVER_INITIALIZE, OBJC_SERVER_OPEN, OBJC_SERVER_SAVE, OBJC_SERVER_CHANGE, OBJC_SERVER_CLOSE,
    OBJC_SERVER_COMPLETION, OBJC_SERVER_HOVER, OBJC_SERVER_SYMBOLS, OBJC_SERVER_FOLDS,
    OBJC_SERVER_DEFINITION, OBJC_SERVER_REFERENCES, OBJC_SERVER_HIGHLIGHTS, OBJC_SERVER_SIGNATURE,
    OBJC_SERVER_PREPARE_RENAME, OBJC_SERVER_RENAME, OBJC_SERVER_FORMAT,
} ObjcServerMethod;

typedef struct ObjcServerRequest {
    StrView uri, text, new_name;
    StrList workspace_roots;
    int line, column;
    bool has_change, include_declaration;
} ObjcServerRequest;

void objc_server_handle(ObjcServer *server, ObjcServerMethod method, const ObjcServerRequest *request,
                        JsonValue *result, Str *error);
int objc_server_cli(ObjcCliMode mode, int argc, char **argv);

// Sending an envelope transfers ownership of the supplied JSON values.
void objc_server_reply(JsonValue *id, JsonValue *result);
void objc_server_reply_error(JsonValue *id, int code, StrView message);
void objc_server_notify(StrView method, JsonValue *params);

#ifdef __cplusplus
}
#endif
#endif
