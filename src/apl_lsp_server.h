#ifndef MEP_APL_LSP_SERVER_H
#define MEP_APL_LSP_SERVER_H

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct AplServer AplServer;

AplServer *apl_server_create(void);
void apl_server_free(AplServer *server);
bool apl_server_running(const AplServer *server);
int apl_server_exit_code(const AplServer *server);
void apl_server_handle(void *server, StrView body);
void apl_server_send(StrView body);

#ifdef __cplusplus
}
#endif
#endif
