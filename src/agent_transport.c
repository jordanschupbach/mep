// The agent-control socket: transport, framing, connections and the ui.*
// method registry. See agent_transport.h.

#include "agent_transport.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/map.h"
#include "base/mem.h"

// --- The ui.* registry (every platform: registering is harmless without a socket) ---

static StrMap g_ui_methods;  // name -> AgentUiMethod
static Mutex g_ui_methods_mutex;
static Once g_ui_methods_once = ONCE_INIT;

static void ui_methods_init(void) {
    strmap_init(&g_ui_methods, sizeof(AgentUiMethod));
    mutex_init(&g_ui_methods_mutex);
}

void agent_ui_method_register(StrView name, AgentUiMethod method) {
    once_run(&g_ui_methods_once, ui_methods_init);
    mutex_lock(&g_ui_methods_mutex);
    bool added = false;
    AgentUiMethod *slot = (AgentUiMethod *)strmap_put(&g_ui_methods, name, &added);
    if (!added && slot->ctx_free) slot->ctx_free(slot->ctx);
    *slot = method;
    mutex_unlock(&g_ui_methods_mutex);
}

const AgentUiMethod *agent_ui_method_find(StrView name) {
    once_run(&g_ui_methods_once, ui_methods_init);
    // Registered at startup and never removed, so the slot outlives the lock.
    mutex_lock(&g_ui_methods_mutex);
    const AgentUiMethod *found = (const AgentUiMethod *)strmap_get(&g_ui_methods, name);
    mutex_unlock(&g_ui_methods_mutex);
    return found;
}

void agent_participant_list_free(AgentParticipantList *list) {
    for (size_t i = 0; i < list->len; i++) {
        str_free(&list->items[i].id);
        str_free(&list->items[i].name);
        str_free(&list->items[i].status);
    }
    array_free(list);
}

#if !defined(__EMSCRIPTEN__) && !defined(_WIN32)

#include <errno.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/un.h>
#include <unistd.h>

#include "base/fs.h"
#include "base/would_block.h"
#include "frame_activity.h"
#include "persist.h"
#include "rpc_framing.h"

static void close_fd(int fd) {
    if (fd >= 0) close(fd);
}

// --- Connections --------------------------------------------------------------------

static AgentConn *conn_new(int fd, int participant_number) {
    AgentConn *c = (AgentConn *)xmalloc(sizeof *c);
    memset(c, 0, sizeof *c);
    c->fd = fd;
    mutex_init(&c->mutex);
    str_appendf(&c->participant_id, "agent-%d", participant_number);
    str_set(&c->display_name, SV_LIT("AI Agent"));
    c->cursor_buffer_id = -1;
    c->terminal_buffer_id = -1;
    return c;
}

// Tears a connection down: marks it closed, unblocks and joins its reader
// thread (shutdown wakes a recv()), closes the socket.
static void conn_free(AgentConn *c) {
    atomic_int_store(&c->closed, 1);
    if (c->fd >= 0) shutdown(c->fd, SHUT_RDWR);
    thread_join(&c->reader);
    close_fd(c->fd);
    str_free(&c->read_buffer);
    for (size_t i = 0; i < c->pending.len; i++) json_free(&c->pending.items[i]);
    array_free(&c->pending);
    mutex_destroy(&c->mutex);
    str_free(&c->participant_id);
    str_free(&c->display_name);
    str_free(&c->status);
    for (size_t i = c->outbox.head; i < c->outbox.len; i++) str_free(&c->outbox.items[i].bytes);
    array_free(&c->outbox);
    free(c);
}

bool agent_conn_is_closed(const AgentConn *conn) { return atomic_int_load(&conn->closed) != 0; }

// One complete framed body: parsed and queued for the main thread; a body
// that isn't a JSON object is dropped silently.
static void on_frame(void *ctx, StrView body) {
    AgentConn *c = (AgentConn *)ctx;
    JsonValue msg;
    json_init(&msg);
    if (!json_parse(body, &msg) || msg.type != JSON_OBJECT) {
        json_free(&msg);
        return;
    }
    mutex_lock(&c->mutex);
    array_push(&c->pending, msg);
    mutex_unlock(&c->mutex);
    activity_wake_main_loop();
}

static void reader_loop(void *ctx) {
    AgentConn *c = (AgentConn *)ctx;
    char chunk[4096];
    for (;;) {
        const ssize_t n = recv(c->fd, chunk, sizeof chunk, 0);
        if (n <= 0) {
            atomic_int_store(&c->closed, 1);
            return;
        }
        str_append_n(&c->read_buffer, chunk, (size_t)n);
        if (!rpc_pump_frames(&c->read_buffer, on_frame, c)) {
            // Unrecoverable framing violation (rpc_framing.h): there is no
            // finding the next message boundary in a byte-count-framed
            // stream once sync is lost. Drop it; a real client reconnects.
            atomic_int_store(&c->closed, 1);
            return;
        }
    }
}

static void outbox_pop_front(AgentConn *c) {
    str_free(&c->outbox.items[c->outbox.head].bytes);
    c->outbox.head++;
    if (c->outbox.head == c->outbox.len) {
        c->outbox.head = c->outbox.len = 0;
    } else if (c->outbox.head >= 64 && c->outbox.head * 2 >= c->outbox.len) {
        // A peer that never quite catches up: slide the queue back down.
        const size_t n = c->outbox.len - c->outbox.head;
        memmove(c->outbox.items, c->outbox.items + c->outbox.head, n * sizeof *c->outbox.items);
        c->outbox.head = 0;
        c->outbox.len = n;
    }
}

bool agent_conn_flush(AgentConn *c) {
    while (c->outbox.head < c->outbox.len && !agent_conn_is_closed(c)) {
        const Str *bytes = &c->outbox.items[c->outbox.head].bytes;
        const ssize_t n =
            send(c->fd, bytes->ptr + c->outbox_front_offset, bytes->len - c->outbox_front_offset, MSG_NOSIGNAL | MSG_DONTWAIT);
        if (n < 0) {
            if (error_would_block(errno) || errno == EINTR) return true;  // not reading now -- retry next frame
            atomic_int_store(&c->closed, 1);  // EPIPE/ECONNRESET/...: peer gone; the poll prunes it
            return false;
        }
        if (n == 0) return true;  // nothing accepted; don't spin
        c->outbox_front_offset += (size_t)n;
        if (c->outbox_front_offset >= bytes->len) {
            c->outbox_bytes -= bytes->len;
            outbox_pop_front(c);
            c->outbox_front_offset = 0;
        }
    }
    return !agent_conn_is_closed(c);
}

// Sheds the oldest droppable entries once the backlog passes the soft cap
// (never a partly written front entry); closes the connection when
// undroppable backlog alone passes the hard cap.
static void trim_outbox(AgentConn *c) {
    if (c->outbox_bytes <= AGENT_OUTBOX_SOFT_BYTES) return;
    AgentOutbox *box = &c->outbox;
    size_t keep = box->head;
    for (size_t i = box->head; i < box->len; i++) {
        const bool partially_sent = i == box->head && c->outbox_front_offset > 0;
        if (c->outbox_bytes > AGENT_OUTBOX_SOFT_BYTES && box->items[i].droppable && !partially_sent) {
            c->outbox_bytes -= box->items[i].bytes.len;
            c->dropped_events++;
            str_free(&box->items[i].bytes);
        } else {
            box->items[keep++] = box->items[i];
        }
    }
    box->len = keep;
    if (box->head == box->len) box->head = box->len = 0;
    if (c->outbox_bytes > AGENT_OUTBOX_HARD_BYTES) {
        atomic_int_store(&c->closed, 1);
        if (c->fd >= 0) shutdown(c->fd, SHUT_RDWR);
    }
}

bool agent_conn_send(AgentConn *c, const JsonValue *message) {
    Str body = STR_INIT;
    json_dump(&body, message);
    AgentOutbound out = {STR_INIT, json_object_get(message, SV_LIT("id")) == NULL};
    rpc_frame_message(&out.bytes, str_view(&body));
    str_free(&body);
    c->outbox_bytes += out.bytes.len;
    array_push(&c->outbox, out);
    trim_outbox(c);
    return agent_conn_flush(c);
}

// --- The server ---------------------------------------------------------------------

typedef struct AgentServer {
    Mutex mutex;  // guards every field below
    int listener_fd;
    // Self-pipe: closing or shutdown()-ing listener_fd from another thread
    // is NOT reliably seen by a concurrent blocking accept() (a live hang,
    // once: mep never exited on :qa!). The accept loop poll()s both;
    // agent_server_stop writes a byte to wakeup_fds[1].
    int wakeup_fds[2];
    Str socket_path;
    Thread accept_thread;
    bool stopping;
    ARRAY(AgentConn *) connections;
    AtomicInt next_participant_id;  // read before taking the mutex
} AgentServer;

static AgentServer g_server;
static Once g_server_once = ONCE_INIT;

static void server_init(void) {
    mutex_init(&g_server.mutex);
    g_server.listener_fd = -1;
    g_server.wakeup_fds[0] = g_server.wakeup_fds[1] = -1;
    atomic_int_store(&g_server.next_participant_id, 1);
}

static AgentServer *server(void) {
    once_run(&g_server_once, server_init);
    return &g_server;
}

typedef struct AcceptArgs {
    int listener_fd, wakeup_fd;
} AcceptArgs;

static void accept_loop(void *ctx) {
    AcceptArgs args = *(AcceptArgs *)ctx;
    free(ctx);
    struct pollfd fds[2] = {{args.listener_fd, POLLIN, 0}, {args.wakeup_fd, POLLIN, 0}};
    for (;;) {
        fds[0].revents = 0;
        fds[1].revents = 0;
        const int ready = poll(fds, 2, -1);
        if (ready < 0) {
            if (errno == EINTR) continue;
            return;
        }
        if (fds[1].revents & POLLIN) return;  // stop woke us
        if (!(fds[0].revents & POLLIN)) continue;
        const int fd = accept(args.listener_fd, NULL, NULL);
        if (fd < 0) {
            if (errno == EINTR || errno == EAGAIN) continue;
            return;  // listener gone or a fatal accept error
        }
        // No SO_SNDTIMEO: writes to this fd never block (agent_conn_send
        // queues what the kernel won't take), so an idle client can't stall
        // the main thread at all.
        AgentServer *s = server();
        AgentConn *conn = conn_new(fd, (int)atomic_int_add(&s->next_participant_id, 1));
        thread_start(&conn->reader, reader_loop, conn);
        mutex_lock(&s->mutex);
        if (s->stopping) {
            mutex_unlock(&s->mutex);
            conn_free(conn);  // stop ran while we were accepting
            return;
        }
        array_push(&s->connections, conn);
        mutex_unlock(&s->mutex);
    }
}

// Removes other instances' leftover *.sock files whose listener is gone (mep
// was killed rather than exiting through stop): left in place, they make
// mep-mcp's socket discovery see several candidates and refuse to guess.
static void prune_stale_sockets(StrView dir, StrView own_path) {
    Str d = str_from(dir);
    StrList names = STRLIST_INIT;
    if (!fs_list_dir(str_cstr(&d), &names)) {
        str_free(&d);
        return;
    }
    for (size_t i = 0; i < names.len; i++) {
        if (!sv_eq_cstr(path_extension(str_view(&names.items[i])), "sock")) continue;
        Str entry = path_join(dir, str_view(&names.items[i]));
        if (sv_eq(str_view(&entry), own_path)) {
            str_free(&entry);
            continue;
        }
        const int fd = socket(AF_UNIX, SOCK_STREAM, 0);
        struct sockaddr_un addr;
        memset(&addr, 0, sizeof addr);
        addr.sun_family = AF_UNIX;
        if (fd < 0 || entry.len >= sizeof addr.sun_path) {
            close_fd(fd);
            str_free(&entry);
            continue;
        }
        memcpy(addr.sun_path, entry.ptr, entry.len);
        // AF_UNIX connect() is a local rendezvous: it returns at once
        // whether or not anything is listening.
        const int rc = connect(fd, (struct sockaddr *)&addr, sizeof addr);
        const int connect_errno = errno;
        close_fd(fd);
        if (rc != 0 && (connect_errno == ECONNREFUSED || connect_errno == ENOENT)) unlink(str_cstr(&entry));
        str_free(&entry);
    }
    strlist_free(&names);
    str_free(&d);
}

void agent_server_start(void) {
    AgentServer *s = server();
    mutex_lock(&s->mutex);
    if (s->listener_fd >= 0) {
        mutex_unlock(&s->mutex);
        return;  // already started
    }
    Str dir = persist_agent_socket_dir();
    Str path = STR_INIT;
    int fd = -1;
    if (!dir.len) {
        fprintf(stderr, "mep: agent socket unavailable (no data directory)\n");
        goto done;
    }
    str_appendf(&path, "%s/%ld.sock", str_cstr(&dir), (long)getpid());
    prune_stale_sockets(str_view(&dir), str_view(&path));
    unlink(str_cstr(&path));  // stale socket left behind if a pid was ever reused

    fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) {
        fprintf(stderr, "mep: agent socket: socket() failed: %s\n", strerror(errno));
        goto done;
    }
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof addr);
    addr.sun_family = AF_UNIX;
    if (path.len >= sizeof addr.sun_path) {
        fprintf(stderr, "mep: agent socket path too long: %s\n", str_cstr(&path));
        close_fd(fd);
        goto done;
    }
    memcpy(addr.sun_path, path.ptr, path.len);
    if (bind(fd, (struct sockaddr *)&addr, sizeof addr) != 0 || listen(fd, 16) != 0) {
        fprintf(stderr, "mep: agent socket: bind/listen failed: %s\n", strerror(errno));
        close_fd(fd);
        unlink(str_cstr(&path));
        goto done;
    }
    chmod(str_cstr(&path), 0600);  // belt-and-suspenders alongside the 0700 socket directory
    if (pipe(s->wakeup_fds) != 0) {
        fprintf(stderr, "mep: agent socket: pipe() failed: %s\n", strerror(errno));
        close_fd(fd);
        unlink(str_cstr(&path));
        goto done;
    }
    s->listener_fd = fd;
    str_set(&s->socket_path, str_view(&path));
    AcceptArgs *args = (AcceptArgs *)xmalloc(sizeof *args);
    args->listener_fd = fd;
    args->wakeup_fd = s->wakeup_fds[0];
    thread_start(&s->accept_thread, accept_loop, args);
    printf("mep: agent socket listening at %s\n", str_cstr(&path));
done:
    str_free(&dir);
    str_free(&path);
    mutex_unlock(&s->mutex);
}

void agent_server_stop(void) {
    AgentServer *s = server();
    mutex_lock(&s->mutex);
    if (s->listener_fd < 0) {
        mutex_unlock(&s->mutex);
        return;
    }
    s->stopping = true;
    const int fd = s->listener_fd;
    const int wakeup_read = s->wakeup_fds[0], wakeup_write = s->wakeup_fds[1];
    Str path = s->socket_path;
    s->socket_path = (Str)STR_INIT;
    Thread accept_thread = s->accept_thread;
    memset(&s->accept_thread, 0, sizeof s->accept_thread);
    AgentConn **connections = s->connections.items;
    const size_t count = s->connections.len;
    s->connections.items = NULL;
    s->connections.len = s->connections.cap = 0;
    s->listener_fd = -1;
    s->wakeup_fds[0] = s->wakeup_fds[1] = -1;
    mutex_unlock(&s->mutex);

    const char byte = 0;
    const ssize_t written = write(wakeup_write, &byte, 1);  // always unblocks the accept loop's poll()
    (void)written;
    thread_join(&accept_thread);
    close_fd(fd);
    close_fd(wakeup_read);
    close_fd(wakeup_write);
    for (size_t i = 0; i < count; i++) conn_free(connections[i]);
    free(connections);
    if (path.len) unlink(str_cstr(&path));
    str_free(&path);
}

void agent_server_poll_once(AgentDispatchFn dispatch, AgentAfterPollFn after, void *ctx) {
    AgentServer *s = server();
    // Snapshot the connections, then dispatch WITHOUT the server mutex:
    // dispatch runs arbitrary editor code, including :AgentSocket, which
    // takes this mutex itself (holding it here once deadlocked the main
    // thread). Connections are only ever freed below, on this thread, so
    // the snapshot's pointers stay valid for this call.
    mutex_lock(&s->mutex);
    if (s->listener_fd < 0) {
        mutex_unlock(&s->mutex);
        return;
    }
    const size_t count = s->connections.len;
    AgentConn **conns = count ? (AgentConn **)xmalloc(xmul(count, sizeof *conns)) : NULL;
    if (count) memcpy(conns, s->connections.items, count * sizeof *conns);
    mutex_unlock(&s->mutex);

    for (size_t k = 0; k < count; k++) {
        AgentConn *conn = conns[k];
        // Retry what earlier frames couldn't write before anything else, so
        // replies and events stay in order.
        agent_conn_flush(conn);
        mutex_lock(&conn->mutex);
        AgentRequestQueue requests = conn->pending;
        conn->pending = (AgentRequestQueue){NULL, 0, 0};
        mutex_unlock(&conn->mutex);
        if (requests.len) activity_note();
        for (size_t i = 0; i < requests.len; i++) {
            const JsonValue *request = &requests.items[i];
            const JsonValue *id = json_object_get(request, SV_LIT("id"));
            const JsonValue *method = json_object_get(request, SV_LIT("method"));
            const StrView method_name = method && method->type == JSON_STRING ? str_view(&method->string) : SV_LIT("");
            const JsonValue *given = json_object_get(request, SV_LIT("params"));
            JsonValue empty;
            json_init(&empty);
            json_set_object(&empty);
            JsonValue result;
            json_init(&result);
            int code = 0;
            Str message = STR_INIT;
            const bool ok = dispatch(ctx, conn, method_name, given ? given : &empty, &result, &code, &message);
            if (id) {
                JsonValue response;
                json_init(&response);
                json_set_object(&response);
                json_set_string(json_object_set(&response, SV_LIT("jsonrpc")), SV_LIT("2.0"));
                json_copy(json_object_set(&response, SV_LIT("id")), id);
                if (ok) {
                    JsonValue *slot = json_object_set(&response, SV_LIT("result"));
                    *slot = result;
                    json_init(&result);
                } else {
                    JsonValue *err = json_object_set(&response, SV_LIT("error"));
                    json_set_object(err);
                    json_set_number(json_object_set(err, SV_LIT("code")), code);
                    json_set_string(json_object_set(err, SV_LIT("message")), str_view(&message));
                }
                agent_conn_send(conn, &response);
                json_free(&response);
            }
            // (no "id": a notification -- its side effects ran, no reply)
            json_free(&result);
            json_free(&empty);
            str_free(&message);
        }
        for (size_t i = 0; i < requests.len; i++) json_free(&requests.items[i]);
        array_free(&requests);
    }

    // After the requests' mutations: the caller diffs editor state and
    // pushes its event.* notifications.
    if (after) after(ctx, conns, count);
    free(conns);

    mutex_lock(&s->mutex);
    size_t keep = 0;
    for (size_t i = 0; i < s->connections.len; i++) {
        AgentConn *c = s->connections.items[i];
        if (agent_conn_is_closed(c)) conn_free(c);
        else s->connections.items[keep++] = c;
    }
    s->connections.len = keep;
    mutex_unlock(&s->mutex);
}

void agent_server_socket_path(Str *out) {
    AgentServer *s = server();
    mutex_lock(&s->mutex);
    str_set(out, str_view(&s->socket_path));
    mutex_unlock(&s->mutex);
}

void agent_server_participants(AgentParticipantList *out) {
    AgentServer *s = server();
    mutex_lock(&s->mutex);
    for (size_t i = 0; i < s->connections.len; i++) {
        const AgentConn *c = s->connections.items[i];
        AgentParticipantInfo p;
        p.id = str_from(str_view(&c->participant_id));
        p.name = str_from(str_view(&c->display_name));
        p.buffer_id = c->cursor_buffer_id;
        p.row = c->cursor.row;
        p.col = c->cursor.col;
        p.has_location = c->cursor_buffer_id >= 0;
        p.status = str_from(str_view(&c->status));
        p.terminal_buffer_id = c->terminal_buffer_id;
        array_push(out, p);
    }
    mutex_unlock(&s->mutex);
}

#else  // wasm / Windows: no agent socket

bool agent_conn_send(AgentConn *conn, const JsonValue *message) {
    (void)conn;
    (void)message;
    return false;
}
bool agent_conn_flush(AgentConn *conn) {
    (void)conn;
    return false;
}
bool agent_conn_is_closed(const AgentConn *conn) {
    (void)conn;
    return true;
}
void agent_server_start(void) {}
void agent_server_stop(void) {}
void agent_server_poll_once(AgentDispatchFn dispatch, AgentAfterPollFn after, void *ctx) {
    (void)dispatch;
    (void)after;
    (void)ctx;
}
void agent_server_socket_path(Str *out) { str_clear(out); }
void agent_server_participants(AgentParticipantList *out) { (void)out; }

#endif
