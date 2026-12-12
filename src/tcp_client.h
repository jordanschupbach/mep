#ifndef MEP_TCP_CLIENT_H
#define MEP_TCP_CLIENT_H

// Minimal async TCP client, added for DAP adapters that speak JSON-RPC
// over a plain TCP socket instead of stdio the way lldb-dap/debugpy do
// (R's vscDebugger is the motivating case: it starts an R process that
// opens a TCP listener, rather than exposing a spawn-and-talk-over-stdio
// binary). Mirrors job.h/JobManager's shape and threading invariant on
// purpose: a background reader thread per connection queues raw bytes,
// and tcp_manager_poll_all() (called once per frame, right next to
// job_manager_poll_all()) is the only place a caller-supplied
// callback ever runs, so Editor/Lua state can be touched from it without
// extra synchronization -- exactly like every other async I/O source in
// this codebase.
//
// Unsupported on the wasm/emscripten build (no raw sockets in a browser
// sandbox) and on Windows (no POSIX sockets here) -- tcp_manager_connect fails
// gracefully there, the same way a job spawn already degrades when an
// external tool is missing.

#include <stdbool.h>
#include <stddef.h>

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct TcpConn TcpConn;

/** @brief Connects (300ms timeout per address) and starts the reader thread; check tcp_conn_connect_failed. */
TcpConn *tcp_conn_open(const char *host, int port);
/** @brief Closes the socket, joins the reader thread and releases. */
void tcp_conn_free(TcpConn *c);
bool tcp_conn_connect_failed(const TcpConn *c);
/** @brief True once the peer closed (or the connect failed). */
bool tcp_conn_finished(const TcpConn *c);
/** @brief Blocking write of all of `data`; false on a socket error. */
bool tcp_conn_send(TcpConn *c, StrView data);
/** @brief Shuts down and closes the socket; the reader thread sees EOF. */
void tcp_conn_close(TcpConn *c);
/** @brief Appends every chunk received since the last call to `out`, oldest first. */
void tcp_conn_drain_raw(TcpConn *c, StrList *out);

// Ids the manager hands out start here, so callers that keep both job and
// TCP clients in one id space (mep.lsp_*) can tell them apart.
#define TCP_CLIENT_ID_BASE (1 << 20)

typedef struct TcpCallbacks {
    void (*on_data_raw)(void *ctx, StrView chunk);
    void (*on_exit)(void *ctx, int code);  // always invoked with -1 (a socket has no exit code)
    void *ctx;
    void (*ctx_free)(void *ctx);  // optional: once the connection's entry is gone
} TcpCallbacks;

/** @brief Opens a connection and registers it; returns its id (TCP_CLIENT_ID_BASE or above). */
int tcp_manager_connect(const char *host, int port, const TcpCallbacks *callbacks);
bool tcp_manager_send(int id, StrView data);
void tcp_manager_close(int id);
bool tcp_manager_is_running(int id);
/** @brief Call once per frame: delivers received data and reports closed connections. */
void tcp_manager_poll_all(void);
void tcp_manager_shutdown_all(void);

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
#include <functional>
#include <string>

#include "base/cxx_shim.h"

constexpr int kTcpClientIdBase = TCP_CLIENT_ID_BASE;

class TcpJsonRpcManager {
public:
    static TcpJsonRpcManager &Instance() {
        static TcpJsonRpcManager instance;
        return instance;
    }
    struct Callbacks {
        std::function<void(const std::string &)> on_data_raw;
        std::function<void(int)> on_exit;
    };
    int Connect(const std::string &host, int port, Callbacks callbacks) {
        auto *box = new Callbacks(std::move(callbacks));
        TcpCallbacks c{};
        if (box->on_data_raw)
            c.on_data_raw = [](void *x, StrView d) { static_cast<Callbacks *>(x)->on_data_raw(mepc::to_std(d)); };
        if (box->on_exit) c.on_exit = [](void *x, int code) { static_cast<Callbacks *>(x)->on_exit(code); };
        c.ctx = box;
        c.ctx_free = [](void *x) { delete static_cast<Callbacks *>(x); };
        return tcp_manager_connect(host.c_str(), port, &c);
    }
    bool Send(int id, const std::string &data) { return tcp_manager_send(id, mepc::sv(data)); }
    void Close(int id) { tcp_manager_close(id); }
    bool IsRunning(int id) const { return tcp_manager_is_running(id); }
    void PollAll() { tcp_manager_poll_all(); }
    void ShutdownAll() { tcp_manager_shutdown_all(); }
};
#endif

#endif  // MEP_TCP_CLIENT_H
