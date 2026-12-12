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

#ifdef __cplusplus
extern "C" {
#endif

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

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
#include <cstdint>
#include <string>

#include "base/cxx_shim.h"

namespace mep::collab {

class WebSocket {
public:
    WebSocket() { websock_init(&ws_, -1); }
    explicit WebSocket(int fd) { websock_init(&ws_, fd); }
    WebSocket(const WebSocket &) = delete;
    WebSocket &operator=(const WebSocket &) = delete;
    WebSocket(WebSocket &&other) noexcept : ws_(other.ws_) { websock_init(&other.ws_, -1); }
    WebSocket &operator=(WebSocket &&other) noexcept {
        if (this != &other) {
            websock_free(&ws_);
            ws_ = other.ws_;
            websock_init(&other.ws_, -1);
        }
        return *this;
    }
    ~WebSocket() { websock_free(&ws_); }
    bool valid() const { return websock_valid(&ws_); }
    int fd() const { return ws_.fd; }
    void Close() { websock_close(&ws_); }
    bool Accept(std::string *request_path, std::string *error) {
        Str p = STR_INIT, e = STR_INIT;
        const bool ok = websock_accept(&ws_, &p, &e);
        if (ok && request_path) *request_path = mepc::to_std(p);
        if (!ok && error) *error = mepc::to_std(e);
        str_free(&p);
        str_free(&e);
        return ok;
    }
    static WebSocket Connect(const std::string &url, std::string *error) {
        WebSocket s;
        Str e = STR_INIT;
        if (!websock_connect(&s.ws_, url.c_str(), &e) && error) *error = mepc::to_std(e);
        str_free(&e);
        return s;
    }
    bool ReceiveText(std::string *text, std::string *error) {
        Str t = STR_INIT, e = STR_INIT;
        const bool ok = websock_receive_text(&ws_, &t, &e);
        if (text) *text = mepc::to_std(t);
        if (!ok && error && e.len) *error = mepc::to_std(e);
        str_free(&t);
        str_free(&e);
        return ok;
    }
    bool SendText(const std::string &text) { return websock_send_text(&ws_, mepc::sv(text)); }
    bool SendClose(uint16_t code = 1000, const std::string &reason = "") {
        return websock_send_close(&ws_, code, mepc::sv(reason));
    }
    WebSock *c() { return &ws_; }

private:
    WebSock ws_;
};

inline std::string QueryValue(const std::string &path, const std::string &key) {
    Str s = STR_INIT;
    collab_query_value(mepc::sv(path), mepc::sv(key), &s);
    return mepc::take_std(s);
}

}  // namespace mep::collab
#endif

#endif  // MEP_COLLAB_WEBSOCKET_H
