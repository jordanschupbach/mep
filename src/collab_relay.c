// mep-collabd: a small self-hosted relay for MEP's operation-based CRDT.
// It deliberately stores no document contents: authenticated clients exchange
// opaque CRDT operations, while this process holds only transient rooms and
// participant presence. Put it behind a TLS reverse proxy for public use.

// Sockets under -std=c17; must precede every system header.
#if !defined(_WIN32) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <openssl/rand.h>

#ifndef _WIN32
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>
#else
#include <winsock2.h>
#include <ws2tcpip.h>
#endif

#include "base/array.h"
#include "base/map.h"
#include "base/mem.h"
#include "base/thread.h"
#include "collab_websocket.h"
#include "json.h"

static void close_fd(int fd) {
#ifdef _WIN32
    closesocket((SOCKET)fd);
#else
    close(fd);
#endif
}

static bool send_all_fd(int fd, StrView message) {
    size_t offset = 0;
    while (offset < message.len) {
#ifdef _WIN32
        const int n = send((SOCKET)fd, message.ptr + offset, (int)(message.len - offset), 0);
#else
        const ssize_t n = send(fd, message.ptr + offset, message.len - offset, MSG_NOSIGNAL);
#endif
        if (n <= 0) return false;
        offset += (size_t)n;
    }
    return true;
}

// Peeks (without consuming) a request head, to tell an upgrade from plain HTTP.
static bool read_http_request(int fd, Str *request) {
    str_clear(request);
    char chunk[1024];
    while (sv_find(str_view(request), SV_LIT("\r\n\r\n"), 0) == SV_NPOS && request->len < (size_t)16 * 1024) {
#ifdef _WIN32
        const int n = recv((SOCKET)fd, chunk, (int)sizeof chunk, MSG_PEEK);
#else
        const ssize_t n = recv(fd, chunk, sizeof chunk, MSG_PEEK);
#endif
        if (n <= 0) return false;
        str_append_n(request, chunk, (size_t)n);
        if (sv_find(str_view(request), SV_LIT("\r\n\r\n"), 0) != SV_NPOS) return true;
        // MSG_PEEK sees the same bytes every time; this path means a peer
        // sent an overlong header, not that we should append duplicates forever.
        if (request->len >= sizeof chunk) return false;
    }
    return sv_find(str_view(request), SV_LIT("\r\n\r\n"), 0) != SV_NPOS;
}

// Reads (consumes) a small non-upgrade HTTP request. The relay API has only
// a session-creation endpoint, so bounded request bodies are enough.
static bool consume_http_request(int fd, Str *request) {
    str_clear(request);
    char chunk[1024];
    while (sv_find(str_view(request), SV_LIT("\r\n\r\n"), 0) == SV_NPOS && request->len < (size_t)16 * 1024) {
#ifdef _WIN32
        const int n = recv((SOCKET)fd, chunk, (int)sizeof chunk, 0);
#else
        const ssize_t n = recv(fd, chunk, sizeof chunk, 0);
#endif
        if (n <= 0) return false;
        str_append_n(request, chunk, (size_t)n);
    }
    return sv_find(str_view(request), SV_LIT("\r\n\r\n"), 0) != SV_NPOS;
}

static void http_reply(int fd, int status, StrView body) {
    const char *reason = status == 200   ? "OK"
                         : status == 201 ? "Created"
                         : status == 401 ? "Unauthorized"
                         : status == 404 ? "Not Found"
                                         : "Bad Request";
    Str out = STR_INIT;
    str_appendf(&out, "HTTP/1.1 %d %s\r\nContent-Type: application/json\r\nContent-Length: %zu\r\nConnection: close\r\n\r\n",
                status, reason, body.len);
    str_append(&out, body);
    send_all_fd(fd, str_view(&out));
    str_free(&out);
}

// `bytes * 2` random characters from a URL-safe alphabet; "" if the RNG fails.
static void random_token(Str *out, size_t bytes) {
    static const char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    str_clear(out);
    unsigned char *random = (unsigned char *)xmalloc(bytes * 2);
    if (RAND_bytes(random, (int)(bytes * 2)) == 1)
        for (size_t i = 0; i < bytes * 2; i++) str_push(out, alphabet[random[i] & 63]);
    free(random);
}

typedef struct Peer {
    Str id;
    Str name;
    WebSock socket;
    Mutex send_mu;
} Peer;

typedef struct Peers {
    Peer **items;
    size_t len, cap;
} Peers;

typedef struct Session {
    Str secret;
    Peers peers;
} Session;

// The relay's state. Every room's peer list is only touched under `mu`, and
// a peer is freed only by its own connection's thread, after removing it
// there -- so a broadcast never reaches a peer that is gone.
static struct {
    Mutex mu;
    StrMap sessions;  // id -> Session
    Str admin_token;
    Str public_url;
} g_relay;

static void message_for(JsonValue *msg, const char *type, const Peer *peer) {
    json_set_object(msg);
    json_set_string(json_object_set(msg, SV_LIT("type")), sv_from_cstr(type));
    json_set_string(json_object_set(msg, SV_LIT("peer")), str_view(&peer->id));
    json_set_string(json_object_set(msg, SV_LIT("name")), str_view(&peer->name));
}

static void send_to(Peer *peer, StrView text) {
    mutex_lock(&peer->send_mu);
    websock_send_text(&peer->socket, text);
    mutex_unlock(&peer->send_mu);
}

static void broadcast_locked(const Session *session, const JsonValue *message, StrView except) {
    Str text = STR_INIT;
    json_dump(&text, message);
    for (size_t i = 0; i < session->peers.len; i++)
        if (!sv_eq(str_view(&session->peers.items[i]->id), except)) send_to(session->peers.items[i], str_view(&text));
    str_free(&text);
}

static void send_roster_locked(const Session *session, Peer *peer) {
    JsonValue welcome;
    json_init(&welcome);
    message_for(&welcome, "welcome", peer);
    JsonValue *roster = json_object_set(&welcome, SV_LIT("peers"));
    json_set_array(roster);
    for (size_t i = 0; i < session->peers.len; i++) {
        const Peer *other = session->peers.items[i];
        if (other == peer) continue;  // a client must never render itself as a remote cursor
        JsonValue *item = json_array_push(roster);
        json_set_object(item);
        json_set_string(json_object_set(item, SV_LIT("peer")), str_view(&other->id));
        json_set_string(json_object_set(item, SV_LIT("name")), str_view(&other->name));
    }
    Str text = STR_INIT;
    json_dump(&text, &welcome);
    send_to(peer, str_view(&text));
    str_free(&text);
    json_free(&welcome);
}

// A plain (non-WebSocket) HTTP request: authenticates and serves POST
// /v1/sessions by minting a new session id/secret, 404/401/400 otherwise.
static void handle_http(int fd) {
    Str request = STR_INIT, auth = STR_INIT, id = STR_INIT, secret = STR_INIT, body = STR_INIT;
    if (!consume_http_request(fd, &request)) goto done;
    {
        const size_t line_end = sv_find(str_view(&request), SV_LIT("\r\n"), 0);
        const StrView line = line_end == SV_NPOS ? str_view(&request) : sv_make(request.ptr, line_end);
        str_appendf(&auth, "\r\nAuthorization: Bearer %s\r\n", str_cstr(&g_relay.admin_token));
        const bool authed = sv_find(str_view(&request), str_view(&auth), 0) != SV_NPOS;
        if (!sv_eq_cstr(line, "POST /v1/sessions HTTP/1.1")) {
            http_reply(fd, 404, SV_LIT("{\"error\":\"not found\"}"));
            goto done;
        }
        if (g_relay.admin_token.len == 0 || !authed) {
            http_reply(fd, 401, SV_LIT("{\"error\":\"admin authorization required\"}"));
            goto done;
        }
    }
    random_token(&id, 10);
    random_token(&secret, 24);
    if (id.len == 0 || secret.len == 0) {
        http_reply(fd, 400, SV_LIT("{\"error\":\"unable to generate session capability\"}"));
        goto done;
    }
    mutex_lock(&g_relay.mu);
    {
        bool added = false;
        Session *session = (Session *)strmap_put(&g_relay.sessions, str_view(&id), &added);
        str_set(&session->secret, str_view(&secret));
    }
    mutex_unlock(&g_relay.mu);
    {
        JsonValue json;
        json_init(&json);
        json_set_object(&json);
        json_set_string(json_object_set(&json, SV_LIT("id")), str_view(&id));
        json_set_string(json_object_set(&json, SV_LIT("secret")), str_view(&secret));
        Str path = STR_INIT;
        str_appendf(&path, "/v1/session/%s", str_cstr(&id));
        json_set_string(json_object_set(&json, SV_LIT("path")), str_view(&path));
        if (g_relay.public_url.len) {
            Str link = STR_INIT;
            str_appendf(&link, "%s/v1/session/%s?secret=%s", str_cstr(&g_relay.public_url), str_cstr(&id), str_cstr(&secret));
            json_set_string(json_object_set(&json, SV_LIT("link")), str_view(&link));
            str_free(&link);
        }
        json_dump(&body, &json);
        json_free(&json);
        str_free(&path);
        http_reply(fd, 201, str_view(&body));
    }
done:
    str_free(&request);
    str_free(&auth);
    str_free(&id);
    str_free(&secret);
    str_free(&body);
}

static void handle_message(StrView session_id, Peer *peer, StrView text) {
    JsonValue message;
    json_init(&message);
    if (!json_parse(text, &message) || message.type != JSON_OBJECT) {
        json_free(&message);
        return;
    }
    const JsonValue *t = json_object_get(&message, SV_LIT("type"));
    const StrView type = t && t->type == JSON_STRING ? str_view(&t->string) : SV_LIT("");
    // Only protocol payloads are accepted. `update` is intentionally opaque
    // to the relay; clients validate and apply CRDT operations.
    if (sv_eq_cstr(type, "update") || sv_eq_cstr(type, "presence") || sv_eq_cstr(type, "sync_request") ||
        sv_eq_cstr(type, "sync_response")) {
        json_set_string(json_object_set(&message, SV_LIT("peer")), str_view(&peer->id));
        json_set_string(json_object_set(&message, SV_LIT("name")), str_view(&peer->name));
        mutex_lock(&g_relay.mu);
        const Session *session = (const Session *)strmap_get(&g_relay.sessions, session_id);
        if (session) broadcast_locked(session, &message, str_view(&peer->id));
        mutex_unlock(&g_relay.mu);
    }
    json_free(&message);
}

static void handle(void *arg) {
    const int fd = (int)(intptr_t)arg;
    Str peek = STR_INIT, path = STR_INIT, error = STR_INIT, secret = STR_INIT, name = STR_INIT, text = STR_INIT;
    Peer *peer = NULL;
    WebSock socket;
    websock_init(&socket, fd);
    if (!read_http_request(fd, &peek)) {
        close_fd(fd);
        socket.fd = -1;
        goto done;
    }
    if (sv_find(str_view(&peek), SV_LIT("Upgrade: websocket"), 0) == SV_NPOS &&
        sv_find(str_view(&peek), SV_LIT("Upgrade: WebSocket"), 0) == SV_NPOS) {
        handle_http(fd);
        close_fd(fd);
        socket.fd = -1;
        goto done;
    }
    if (!websock_accept(&socket, &path, &error)) goto done;
    {
        static const char prefix[] = "/v1/session/";
        const size_t query = sv_find_char(str_view(&path), '?', 0);
        const StrView route = query == SV_NPOS ? str_view(&path) : sv_make(path.ptr, query);
        if (!sv_starts_with(route, sv_from_cstr(prefix)) || route.len == sizeof prefix - 1) {
            websock_send_close(&socket, 1008, SV_LIT("unknown session"));
            goto done;
        }
        Str session_id = str_from(sv_tail(route, sizeof prefix - 1));
        collab_query_value(str_view(&path), SV_LIT("secret"), &secret);
        collab_query_value(str_view(&path), SV_LIT("name"), &name);
        peer = (Peer *)xcalloc(1, sizeof *peer);
        random_token(&peer->id, 8);
        str_set(&peer->name, name.len ? sv_make(name.ptr, name.len < 80 ? name.len : 80) : SV_LIT("Anonymous"));
        peer->socket = socket;
        websock_init(&socket, -1);
        mutex_init(&peer->send_mu);
        bool joined = false;
        mutex_lock(&g_relay.mu);
        Session *session = (Session *)strmap_get(&g_relay.sessions, str_view(&session_id));
        if (!session || !sv_eq(str_view(&session->secret), str_view(&secret))) {
            websock_send_close(&peer->socket, 1008, SV_LIT("invalid session capability"));
        } else {
            array_push(&session->peers, peer);
            send_roster_locked(session, peer);
            JsonValue join;
            json_init(&join);
            message_for(&join, "peer_join", peer);
            broadcast_locked(session, &join, str_view(&peer->id));
            json_free(&join);
            joined = true;
        }
        mutex_unlock(&g_relay.mu);
        if (joined) {
            while (websock_receive_text(&peer->socket, &text, &error)) handle_message(str_view(&session_id), peer, str_view(&text));
            mutex_lock(&g_relay.mu);
            session = (Session *)strmap_get(&g_relay.sessions, str_view(&session_id));
            if (session) {
                // Remove this disconnecting peer from the room's peer list.
                size_t keep = 0;
                for (size_t i = 0; i < session->peers.len; i++)
                    if (session->peers.items[i] != peer) session->peers.items[keep++] = session->peers.items[i];
                session->peers.len = keep;
                JsonValue leave;
                json_init(&leave);
                message_for(&leave, "peer_leave", peer);
                broadcast_locked(session, &leave, str_view(&peer->id));
                json_free(&leave);
            }
            mutex_unlock(&g_relay.mu);
        }
        str_free(&session_id);
    }
done:
    if (peer) {
        websock_free(&peer->socket);
        mutex_destroy(&peer->send_mu);
        str_free(&peer->id);
        str_free(&peer->name);
        free(peer);
    }
    websock_free(&socket);
    str_free(&peek);
    str_free(&path);
    str_free(&error);
    str_free(&secret);
    str_free(&name);
    str_free(&text);
}

static int listen_on(uint16_t *port, bool loopback) {
    const int fd = (int)socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    int yes = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, (const char *)&yes, sizeof yes);
    struct sockaddr_in address;
    memset(&address, 0, sizeof address);
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(loopback ? INADDR_LOOPBACK : INADDR_ANY);
    address.sin_port = htons(*port);
    if (bind(fd, (struct sockaddr *)&address, sizeof address) != 0 || listen(fd, 64) != 0) {
        close_fd(fd);
        return -1;
    }
    if (!*port) {
#ifdef _WIN32
        int length = sizeof address;
#else
        socklen_t length = sizeof address;
#endif
        if (getsockname(fd, (struct sockaddr *)&address, &length) != 0) {
            close_fd(fd);
            return -1;
        }
        *port = ntohs(address.sin_port);
    }
    return fd;
}

// Entry point: port/admin-token/public-url from env vars and flags, then one
// detached thread per accepted connection.
int main(int argc, char **argv) {
    uint16_t port = 8787;
    bool loopback = false;
    const char *admin_token_env = getenv("MEP_COLLAB_ADMIN_TOKEN");
    const char *public_url_env = getenv("MEP_COLLAB_PUBLIC_URL");
    mutex_init(&g_relay.mu);
    strmap_init(&g_relay.sessions, sizeof(Session));
    str_set(&g_relay.admin_token, sv_from_cstr(admin_token_env ? admin_token_env : ""));
    str_set(&g_relay.public_url, sv_from_cstr(public_url_env ? public_url_env : ""));
    for (int i = 1; i < argc; ++i) {
        const char *arg = argv[i];
        if (strcmp(arg, "--port") == 0 && i + 1 < argc) port = (uint16_t)atoi(argv[++i]);
        else if (strcmp(arg, "--loopback") == 0) loopback = true;
        else if (strcmp(arg, "--admin-token") == 0 && i + 1 < argc) str_set(&g_relay.admin_token, sv_from_cstr(argv[++i]));
        else if (strcmp(arg, "--public-url") == 0 && i + 1 < argc) str_set(&g_relay.public_url, sv_from_cstr(argv[++i]));
        else if (strcmp(arg, "--help") == 0) {
            printf("Usage: mep-collabd [--port 8787] [--loopback] [--admin-token TOKEN] [--public-url wss://host]\n");
            return 0;
        }
    }
    if (g_relay.admin_token.len == 0) {
        fprintf(stderr, "mep-collabd: set MEP_COLLAB_ADMIN_TOKEN or --admin-token\n");
        return 2;
    }
    while (g_relay.public_url.len && g_relay.public_url.ptr[g_relay.public_url.len - 1] == '/')
        str_truncate(&g_relay.public_url, g_relay.public_url.len - 1);
#ifdef _WIN32
    WSADATA data;
    if (WSAStartup(MAKEWORD(2, 2), &data) != 0) return 2;
#endif
    const int listener = listen_on(&port, loopback);
    if (listener < 0) {
        fprintf(stderr, "mep-collabd: unable to listen on port %u\n", (unsigned)port);
        return 1;
    }
    printf("mep-collabd listening on %s:%u\n", loopback ? "127.0.0.1" : "0.0.0.0", (unsigned)port);
    fflush(stdout);
    for (;;) {
        const int client = (int)accept(listener, NULL, NULL);
        if (client < 0) continue;
        // Each accepted client on its own detached thread.
        Thread t;
        if (thread_start(&t, handle, (void *)(intptr_t)client)) thread_detach(&t);
        else close_fd(client);
    }
}
