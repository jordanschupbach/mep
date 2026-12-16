#ifndef MEP_COLLAB_WEBSOCKET_H
#define MEP_COLLAB_WEBSOCKET_H

// Small synchronous RFC 6455 WebSocket implementation used by mep-collabd
// and the collaboration session. It intentionally has no HTTP/WebSocket
// dependency; OpenSSL is used only for SHA-1 during the WebSocket upgrade
// handshake (and TLS for wss://). collab_websocket_stub.c stands in for
// collab_websocket.c in a build without OpenSSL.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "base/str.h"

typedef struct ssl_st SSL;
typedef struct ssl_ctx_st SSL_CTX;

typedef struct WebSock {
    int fd;  // -1: not connected
    SSL *ssl;
    SSL_CTX *ssl_ctx;
    bool peer_frames_masked;  // a server receives masked frames; a client unmasked ones
    Str receive_buffer;       // bytes already read past a handshake
} WebSock;

/** @brief Wraps an already-connected socket (or -1 for an invalid one). */
void websock_init(WebSock *ws, int fd);
/** @brief Closes and releases everything. */
void websock_free(WebSock *ws);
static inline bool websock_valid(const WebSock *ws) { return ws->fd >= 0; }
/**
 * @brief Shuts the socket down (unblocking a thread waiting in recv) and closes it. Deliberately no TLS
 * close-notify: SSL_shutdown may wait for the peer and would make :CollabLeave hang on a broken network.
 */
void websock_close(WebSock *ws);
// Performs a server-side HTTP Upgrade. `request_path` receives the target
// (including query string) after a successful handshake.
bool websock_accept(WebSock *ws, Str *request_path, Str *error);
// Connects to ws:// or wss:// (replacing `*out`, invalid on failure). TLS
// certificate and hostname verification are enabled for wss:// connections.
bool websock_connect(WebSock *out, const char *url, Str *error);
// Reads one complete text message into `*text`. Ping/Pong frames are
// handled here. Returns false on close, malformed input, or an I/O error.
bool websock_receive_text(WebSock *ws, Str *text, Str *error);
bool websock_send_text(WebSock *ws, StrView text);
bool websock_send_close(WebSock *ws, uint16_t code, StrView reason);

// A percent-decoding query helper: the value of `key` in the query string
// of `path` into `*out`. Absent keys and malformed percent escapes give an
// empty string rather than an attempt to repair the input.
void collab_query_value(StrView path, StrView key, Str *out);

#endif  // MEP_COLLAB_WEBSOCKET_H
