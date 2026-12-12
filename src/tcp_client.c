// getaddrinfo & co under -std=c17; must precede every system header.
#if !defined(_WIN32) && !defined(__EMSCRIPTEN__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif

#include "tcp_client.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/mem.h"
#include "base/thread.h"
#include "frame_activity.h"

#if !defined(__EMSCRIPTEN__) && !defined(_WIN32)
#define MEP_TCP_POSIX 1
#include <fcntl.h>
#include <netdb.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
#else
#define MEP_TCP_POSIX 0
#endif

#define CONNECT_TIMEOUT_MS 300
#define READ_CHUNK_SIZE 4096

struct TcpConn {
    int fd;
    Thread reader;
    bool reader_started;
    Mutex mu;
    StrList pending;
    AtomicInt finished;
    bool connect_failed;
};

#if MEP_TCP_POSIX
static void reader_loop(void *arg) {
    TcpConn *c = (TcpConn *)arg;
    char buf[READ_CHUNK_SIZE];
    for (;;) {
        const ssize_t n = read(c->fd, buf, sizeof buf);
        if (n > 0) {
            mutex_lock(&c->mu);
            strlist_push(&c->pending, sv_make(buf, (size_t)n));
            mutex_unlock(&c->mu);
            activity_wake_main_loop();
        } else if (n == 0) {
            break;  // peer closed
        } else {
            if (errno == EINTR) continue;
            break;  // socket error/closed out from under us
        }
    }
    atomic_int_store(&c->finished, 1);
}

// The first address that accepts within the timeout, as a blocking socket;
// -1 if none does.
static int connect_any(const char *host, int port) {
    struct addrinfo hints;
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    struct addrinfo *res = NULL;
    char port_text[16];
    snprintf(port_text, sizeof port_text, "%d", port);
    if (getaddrinfo(host, port_text, &hints, &res) != 0 || res == NULL) return -1;
    int fd = -1;
    for (struct addrinfo *rp = res; rp != NULL; rp = rp->ai_next) {
        fd = socket(rp->ai_family, rp->ai_socktype, rp->ai_protocol);
        if (fd < 0) continue;
        const int flags = fcntl(fd, F_GETFL, 0);
        fcntl(fd, F_SETFL, flags | O_NONBLOCK);
        int rc = connect(fd, rp->ai_addr, rp->ai_addrlen);
        if (rc == 0) break;  // connected immediately (rare for TCP, but handle it)
        if (errno != EINPROGRESS) {
            close(fd);
            fd = -1;
            continue;
        }
        fd_set wfds;
        FD_ZERO(&wfds);
        FD_SET(fd, &wfds);
        struct timeval tv;
        tv.tv_sec = CONNECT_TIMEOUT_MS / 1000;
        tv.tv_usec = (CONNECT_TIMEOUT_MS % 1000) * 1000;
        rc = select(fd + 1, NULL, &wfds, NULL, &tv);
        if (rc <= 0) {
            close(fd);
            fd = -1;
            continue;
        }
        int err = 0;
        socklen_t len = sizeof err;
        getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &len);
        if (err != 0) {
            close(fd);
            fd = -1;
            continue;
        }
        break;  // connected
    }
    freeaddrinfo(res);
    if (fd >= 0) {
        // Back to blocking mode -- the reader thread's loop is a plain
        // blocking read(), same shape as a job's pipe reads.
        const int flags = fcntl(fd, F_GETFL, 0);
        fcntl(fd, F_SETFL, flags & ~O_NONBLOCK);
    }
    return fd;
}
#endif

TcpConn *tcp_conn_open(const char *host, int port) {
    TcpConn *c = (TcpConn *)xcalloc(1, sizeof *c);
    c->fd = -1;
    mutex_init(&c->mu);
#if MEP_TCP_POSIX
    c->fd = connect_any(host, port);
    if (c->fd < 0 || !(c->reader_started = thread_start(&c->reader, reader_loop, c))) {
        if (c->fd >= 0) close(c->fd);
        c->fd = -1;
        c->connect_failed = true;
        atomic_int_store(&c->finished, 1);
    }
#else
    (void)host;
    (void)port;
    c->connect_failed = true;
    atomic_int_store(&c->finished, 1);
#endif
    return c;
}

void tcp_conn_close(TcpConn *c) {
#if MEP_TCP_POSIX
    if (c->fd >= 0) {
        shutdown(c->fd, SHUT_RDWR);
        close(c->fd);
        c->fd = -1;
    }
#else
    (void)c;
#endif
}

void tcp_conn_free(TcpConn *c) {
    if (!c) return;
    tcp_conn_close(c);
    if (c->reader_started) thread_join(&c->reader);
    strlist_free(&c->pending);
    mutex_destroy(&c->mu);
    free(c);
}

bool tcp_conn_connect_failed(const TcpConn *c) { return c->connect_failed; }
bool tcp_conn_finished(const TcpConn *c) { return atomic_int_load(&c->finished) != 0; }

bool tcp_conn_send(TcpConn *c, StrView data) {
#if MEP_TCP_POSIX
    if (c->fd < 0) return false;
    size_t total = 0;
    while (total < data.len) {
        const ssize_t n = write(c->fd, data.ptr + total, data.len - total);
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        total += (size_t)n;
    }
    return true;
#else
    (void)c;
    (void)data;
    return false;
#endif
}

void tcp_conn_drain_raw(TcpConn *c, StrList *out) {
    mutex_lock(&c->mu);
    for (size_t i = 0; i < c->pending.len; i++) {
        out->items = (Str *)array_grow_(out->items, &out->cap, out->len + 1, sizeof *out->items);
        out->items[out->len++] = c->pending.items[i];  // moved
    }
    c->pending.len = 0;
    mutex_unlock(&c->mu);
}

// --- The manager -------------------------------------------------------------------

typedef struct TcpEntry {
    int id;
    TcpConn *conn;
    TcpCallbacks callbacks;
    bool exit_reported;
} TcpEntry;

static struct {
    TcpEntry *items;
    size_t len, cap;
} g_conns;
static int g_next_id = TCP_CLIENT_ID_BASE;

int tcp_manager_connect(const char *host, int port, const TcpCallbacks *callbacks) {
    TcpEntry e;
    memset(&e, 0, sizeof e);
    e.id = g_next_id++;
    e.conn = tcp_conn_open(host, port);
    if (callbacks) e.callbacks = *callbacks;
    array_push(&g_conns, e);
    return e.id;
}

static TcpConn *find(int id) {
    for (size_t i = 0; i < g_conns.len; i++)
        if (g_conns.items[i].id == id) return g_conns.items[i].conn;
    return NULL;
}

bool tcp_manager_send(int id, StrView data) {
    TcpConn *c = find(id);
    return c ? tcp_conn_send(c, data) : false;
}

void tcp_manager_close(int id) {
    TcpConn *c = find(id);
    if (c) tcp_conn_close(c);
}

bool tcp_manager_is_running(int id) {
    TcpConn *c = find(id);
    return c ? !tcp_conn_finished(c) : false;
}

static void drop_entry(TcpEntry *e) {
    tcp_conn_free(e->conn);
    if (e->callbacks.ctx_free) e->callbacks.ctx_free(e->callbacks.ctx);
}

void tcp_manager_poll_all(void) {
    // Same index-snapshot-then-copy-callbacks discipline as
    // job_manager_poll_all (see its own comment for the full rationale): a
    // callback below could in principle reconnect (re-entering connect,
    // which appends to the entries), so this loop must not hold a pointer
    // into the entry array across a callback call.
    const size_t n = g_conns.len;
    for (size_t i = 0; i < n; i++) {
        TcpConn *conn = g_conns.items[i].conn;
        const TcpCallbacks cb = g_conns.items[i].callbacks;
        if (cb.on_data_raw) {
            StrList chunks = STRLIST_INIT;
            tcp_conn_drain_raw(conn, &chunks);
            for (size_t k = 0; k < chunks.len; k++) {
                activity_note();
                cb.on_data_raw(cb.ctx, str_view(&chunks.items[k]));
            }
            strlist_free(&chunks);
        }
        if (tcp_conn_finished(conn) && !g_conns.items[i].exit_reported) {
            g_conns.items[i].exit_reported = true;
            if (cb.on_exit) cb.on_exit(cb.ctx, -1);
        }
    }
    size_t keep = 0;
    for (size_t i = 0; i < g_conns.len; i++) {
        if (g_conns.items[i].exit_reported) drop_entry(&g_conns.items[i]);
        else g_conns.items[keep++] = g_conns.items[i];
    }
    g_conns.len = keep;
}

void tcp_manager_shutdown_all(void) {
    for (size_t i = 0; i < g_conns.len; i++) tcp_conn_close(g_conns.items[i].conn);
    for (size_t i = 0; i < g_conns.len; i++) drop_entry(&g_conns.items[i]);
    g_conns.len = 0;
}
