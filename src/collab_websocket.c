// getaddrinfo & co under -std=c17; must precede every system header.
#if !defined(_WIN32) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif

#include "collab_websocket.h"

#include <ctype.h>
#include <limits.h>
#include <string.h>

#include <openssl/rand.h>
#include <openssl/sha.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <netdb.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>
#endif

#define MAX_HTTP_HEADER ((size_t)16 * 1024)
#define MAX_MESSAGE ((uint64_t)8 * 1024 * 1024)
#define WS_GUID "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"

static void close_fd(int fd) {
#ifdef _WIN32
    closesocket((SOCKET)fd);
#else
    close(fd);
#endif
}

// Shuts down both directions, to unblock a thread waiting in recv().
static void shutdown_fd(int fd) {
#ifdef _WIN32
    shutdown((SOCKET)fd, SD_BOTH);
#else
    shutdown(fd, SHUT_RDWR);
#endif
}

static StrView trim(StrView v) {
    size_t a = 0, z = v.len;
    while (a < z && strchr(" \t\r\n", v.ptr[a])) a++;
    while (z > a && strchr(" \t\r\n", v.ptr[z - 1])) z--;
    return sv_make(v.ptr + a, z - a);
}

static void base64(Str *out, const unsigned char *data, size_t size) {
    static const char kAlphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    str_clear(out);
    for (size_t i = 0; i < size; i += 3) {
        const uint32_t a = data[i];
        const uint32_t b = i + 1 < size ? data[i + 1] : 0;
        const uint32_t c = i + 2 < size ? data[i + 2] : 0;
        const uint32_t chunk = (a << 16) | (b << 8) | c;
        str_push(out, kAlphabet[(chunk >> 18) & 63]);
        str_push(out, kAlphabet[(chunk >> 12) & 63]);
        str_push(out, i + 1 < size ? kAlphabet[(chunk >> 6) & 63] : '=');
        str_push(out, i + 2 < size ? kAlphabet[chunk & 63] : '=');
    }
}

// The Sec-WebSocket-Accept value for `key`.
static void accept_key(Str *out, StrView key) {
    Str seed = str_from(key);
    str_append(&seed, SV_LIT(WS_GUID));
    unsigned char digest[SHA_DIGEST_LENGTH];
    SHA1((const unsigned char *)seed.ptr, seed.len, digest);
    base64(out, digest, sizeof digest);
    str_free(&seed);
}

// Whether a comma-separated header value has `needle` as one of its
// tokens, ignoring case and surrounding whitespace.
static bool header_has_token(StrView value, StrView needle) {
    size_t pos = 0;
    for (;;) {
        const size_t comma = sv_find_char(value, ',', pos);
        const StrView token = trim(sv_make(value.ptr + pos, (comma == SV_NPOS ? value.len : comma) - pos));
        if (sv_eq_ignore_ascii_case(token, needle)) return true;
        if (comma == SV_NPOS) return false;
        pos = comma + 1;
    }
}

static void set_error(Str *error, const char *msg) {
    if (error) str_set(error, sv_from_cstr(msg));
}

void websock_init(WebSock *ws, int fd) {
    ws->fd = fd;
    ws->ssl = NULL;
    ws->ssl_ctx = NULL;
    ws->peer_frames_masked = true;
    ws->receive_buffer = (Str)STR_INIT;
}

void websock_close(WebSock *ws) {
    // Close is also used to interrupt a worker blocked in recv(). Do the
    // kernel shutdown first; SSL_shutdown may wait for a peer close-notify
    // and would make :CollabLeave hang indefinitely on a broken network.
    if (ws->fd >= 0) shutdown_fd(ws->fd);
    if (ws->ssl) {
        SSL_free(ws->ssl);
        ws->ssl = NULL;
    }
    if (ws->ssl_ctx) {
        SSL_CTX_free(ws->ssl_ctx);
        ws->ssl_ctx = NULL;
    }
    if (ws->fd >= 0) {
        close_fd(ws->fd);
        ws->fd = -1;
    }
}

void websock_free(WebSock *ws) {
    websock_close(ws);
    str_free(&ws->receive_buffer);
}

static bool send_all(WebSock *ws, const void *data, size_t size) {
    const char *p = (const char *)data;
    while (size > 0) {
        int sent = 0;
        if (ws->ssl) {
            sent = SSL_write(ws->ssl, p, (int)(size < INT_MAX ? size : INT_MAX));
        } else {
#ifdef _WIN32
            sent = send((SOCKET)ws->fd, p, (int)(size < INT_MAX ? size : INT_MAX), 0);
#else
            sent = (int)send(ws->fd, p, size, MSG_NOSIGNAL);
#endif
        }
        if (sent <= 0) return false;
        p += sent;
        size -= (size_t)sent;
    }
    return true;
}

static bool receive_exact(WebSock *ws, void *data, size_t size) {
    char *p = (char *)data;
    if (ws->receive_buffer.len) {
        const size_t available = size < ws->receive_buffer.len ? size : ws->receive_buffer.len;
        memcpy(p, ws->receive_buffer.ptr, available);
        str_erase(&ws->receive_buffer, 0, available);
        p += available;
        size -= available;
    }
    while (size > 0) {
        int received = 0;
        if (ws->ssl) {
            received = SSL_read(ws->ssl, p, (int)(size < INT_MAX ? size : INT_MAX));
        } else {
#ifdef _WIN32
            received = recv((SOCKET)ws->fd, p, (int)(size < INT_MAX ? size : INT_MAX), 0);
#else
            received = (int)recv(ws->fd, p, size, 0);
#endif
        }
        if (received <= 0) return false;
        p += received;
        size -= (size_t)received;
    }
    return true;
}

bool websock_accept(WebSock *ws, Str *request_path, Str *error) {
    Str request = STR_INIT;
    char chunk[1024];
    bool ok = false;
    while (sv_find(str_view(&request), SV_LIT("\r\n\r\n"), 0) == SV_NPOS) {
#ifdef _WIN32
        const int n = recv((SOCKET)ws->fd, chunk, (int)sizeof chunk, 0);
#else
        const ssize_t n = recv(ws->fd, chunk, sizeof chunk, 0);
#endif
        if (n <= 0) {
            set_error(error, "connection closed during HTTP upgrade");
            goto done;
        }
        str_append_n(&request, chunk, (size_t)n);
        if (request.len > MAX_HTTP_HEADER) {
            set_error(error, "HTTP upgrade headers too large");
            goto done;
        }
    }
    {
        const size_t header_end = sv_find(str_view(&request), SV_LIT("\r\n\r\n"), 0);
        const StrView head = sv_make(request.ptr, header_end);
        // The request line: method, target, version (as `>>` would split it).
        size_t eol = sv_find_char(head, '\n', 0);
        if (eol == SV_NPOS) eol = head.len;
        if (head.len == 0) {
            set_error(error, "missing HTTP request line");
            goto done;
        }
        StrView words[3] = {{NULL, 0}, {NULL, 0}, {NULL, 0}};
        {
            size_t i = 0;
            for (int w = 0; w < 3; w++) {
                while (i < eol && isspace((unsigned char)head.ptr[i])) i++;
                const size_t s = i;
                while (i < eol && !isspace((unsigned char)head.ptr[i])) i++;
                words[w] = sv_make(head.ptr + s, i - s);
            }
        }
        if (!sv_eq_cstr(words[0], "GET") || words[1].len == 0 || !sv_starts_with(words[2], SV_LIT("HTTP/"))) {
            set_error(error, "expected HTTP GET upgrade");
            goto done;
        }
        StrView key = SV_LIT(""), upgrade = SV_LIT(""), connection = SV_LIT(""), ws_version = SV_LIT("");
        size_t pos = eol + 1;
        while (pos < head.len) {
            size_t nl = sv_find_char(head, '\n', pos);
            if (nl == SV_NPOS) nl = head.len;
            StrView line = sv_make(head.ptr + pos, nl - pos);
            pos = nl + 1;
            if (line.len && line.ptr[line.len - 1] == '\r') line.len--;
            const size_t colon = sv_find_char(line, ':', 0);
            if (colon == SV_NPOS) continue;
            const StrView name = trim(sv_make(line.ptr, colon));
            const StrView value = trim(sv_tail(line, colon + 1));
            if (sv_eq_ignore_ascii_case(name, SV_LIT("sec-websocket-key"))) key = value;
            else if (sv_eq_ignore_ascii_case(name, SV_LIT("upgrade"))) upgrade = value;
            else if (sv_eq_ignore_ascii_case(name, SV_LIT("connection"))) connection = value;
            else if (sv_eq_ignore_ascii_case(name, SV_LIT("sec-websocket-version"))) ws_version = value;
        }
        if (key.len == 0 || !sv_eq_ignore_ascii_case(upgrade, SV_LIT("websocket")) ||
            !header_has_token(connection, SV_LIT("upgrade")) || !sv_eq_cstr(ws_version, "13")) {
            set_error(error, "invalid WebSocket upgrade headers");
            goto done;
        }
        Str accept = STR_INIT, response = STR_INIT;
        accept_key(&accept, key);
        str_appendf(&response,
                    "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                    "Sec-WebSocket-Accept: %s\r\n\r\n",
                    str_cstr(&accept));
        const bool sent = send_all(ws, response.ptr, response.len);
        str_free(&accept);
        str_free(&response);
        if (!sent) {
            set_error(error, "unable to send WebSocket upgrade");
            goto done;
        }
        // recv() may have returned the first WebSocket frame along with
        // the HTTP headers. Keep those bytes for receive_exact rather than
        // dropping them at the upgrade boundary.
        str_set(&ws->receive_buffer, sv_tail(str_view(&request), header_end + 4));
        if (request_path) str_set(request_path, words[1]);
        ok = true;
    }
done:
    str_free(&request);
    return ok;
}

// Fails a connect: releases what was set up and reports why.
static bool connect_fail(WebSock *ws, Str *error, const char *msg) {
    websock_close(ws);
    str_clear(&ws->receive_buffer);
    set_error(error, msg);
    return false;
}

bool websock_connect(WebSock *out, const char *url_cstr, Str *error) {
    websock_free(out);
    websock_init(out, -1);
    const StrView url = sv_from_cstr(url_cstr);
    const bool secure = sv_starts_with(url, SV_LIT("wss://"));
    const bool plain = sv_starts_with(url, SV_LIT("ws://"));
    if (!secure && !plain) return connect_fail(out, error, "collaboration URL must start with ws:// or wss://");
    const StrView rest = sv_tail(url, secure ? 6 : 5);
    const size_t slash = sv_find_char(rest, '/', 0);
    const StrView authority = slash == SV_NPOS ? rest : sv_make(rest.ptr, slash);
    const StrView path = slash == SV_NPOS ? SV_LIT("/") : sv_tail(rest, slash);
    Str host = str_from(authority), port = str_from_cstr(secure ? "443" : "80");
    const size_t colon = sv_rfind_char(authority, ':');
    if (colon != SV_NPOS && sv_find_char(authority, ']', 0) == SV_NPOS) {
        str_set(&host, sv_make(authority.ptr, colon));
        str_set(&port, sv_tail(authority, colon + 1));
    }
    bool ok = false;
    Str key = STR_INIT, request = STR_INIT, response = STR_INIT, expected = STR_INIT;
    struct addrinfo hints, *addresses = NULL;
    if (host.len == 0 || port.len == 0) {
        connect_fail(out, error, "invalid collaboration URL");
        goto done;
    }
    memset(&hints, 0, sizeof hints);
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_family = AF_UNSPEC;
    if (getaddrinfo(str_cstr(&host), str_cstr(&port), &hints, &addresses) != 0) {
        connect_fail(out, error, "unable to resolve relay host");
        goto done;
    }
    {
        int sock_fd = -1;
        for (struct addrinfo *it = addresses; it; it = it->ai_next) {
            sock_fd = (int)socket(it->ai_family, it->ai_socktype, it->ai_protocol);
            #ifdef _WIN32
            if (sock_fd >= 0 && connect((SOCKET)sock_fd, it->ai_addr, (int)it->ai_addrlen) == 0) break;
#else
            if (sock_fd >= 0 && connect(sock_fd, it->ai_addr, it->ai_addrlen) == 0) break;
#endif
            if (sock_fd >= 0) {
                close_fd(sock_fd);
                sock_fd = -1;
            }
        }
        freeaddrinfo(addresses);
        if (sock_fd < 0) {
            connect_fail(out, error, "unable to connect to relay");
            goto done;
        }
        out->fd = sock_fd;
        out->peer_frames_masked = false;
    }
    if (secure) {
        out->ssl_ctx = SSL_CTX_new(TLS_client_method());
        if (!out->ssl_ctx || SSL_CTX_set_default_verify_paths(out->ssl_ctx) != 1) {
            connect_fail(out, error, "unable to initialize TLS trust store");
            goto done;
        }
        SSL_CTX_set_verify(out->ssl_ctx, SSL_VERIFY_PEER, NULL);
        out->ssl = SSL_new(out->ssl_ctx);
        if (!out->ssl || SSL_set_tlsext_host_name(out->ssl, str_cstr(&host)) != 1 ||
            SSL_set1_host(out->ssl, str_cstr(&host)) != 1) {
            connect_fail(out, error, "unable to initialize TLS connection");
            goto done;
        }
        SSL_set_fd(out->ssl, out->fd);
        if (SSL_connect(out->ssl) != 1 || SSL_get_verify_result(out->ssl) != X509_V_OK) {
            connect_fail(out, error, "TLS certificate verification failed");
            goto done;
        }
    }
    {
        unsigned char nonce[16];
        if (RAND_bytes(nonce, sizeof nonce) != 1) {
            connect_fail(out, error, "unable to create WebSocket nonce");
            goto done;
        }
        base64(&key, nonce, sizeof nonce);
    }
    str_appendf(&request,
                "GET %.*s HTTP/1.1\r\nHost: %.*s\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Version: "
                "13\r\nSec-WebSocket-Key: %s\r\n\r\n",
                (int)path.len, path.ptr, (int)authority.len, authority.ptr, str_cstr(&key));
    if (!send_all(out, request.ptr, request.len)) {
        connect_fail(out, error, "unable to request WebSocket upgrade");
        goto done;
    }
    while (sv_find(str_view(&response), SV_LIT("\r\n\r\n"), 0) == SV_NPOS && response.len < MAX_HTTP_HEADER) {
        char c;
        if (!receive_exact(out, &c, 1)) {
            connect_fail(out, error, "relay closed during WebSocket upgrade");
            goto done;
        }
        str_push(&response, c);
    }
    if (!sv_starts_with(str_view(&response), SV_LIT("HTTP/1.1 101"))) {
        connect_fail(out, error, "relay rejected WebSocket upgrade");
        goto done;
    }
    {
        Str accept = STR_INIT;
        accept_key(&accept, str_view(&key));
        str_set(&expected, SV_LIT("Sec-WebSocket-Accept: "));
        str_append(&expected, str_view(&accept));
        str_free(&accept);
    }
    if (sv_find(str_view(&response), str_view(&expected), 0) == SV_NPOS) {
        connect_fail(out, error, "relay returned invalid WebSocket accept key");
        goto done;
    }
    ok = true;
done:
    str_free(&host);
    str_free(&port);
    str_free(&key);
    str_free(&request);
    str_free(&response);
    str_free(&expected);
    return ok;
}

static bool send_frame(WebSock *ws, uint8_t opcode, const uint8_t *data, size_t size) {
    if (!websock_valid(ws) || size > MAX_MESSAGE) return false;
    uint8_t header[14];
    size_t hlen = 0;
    header[hlen++] = (uint8_t)(0x80 | opcode);
    const bool mask = !ws->peer_frames_masked;
    if (size < 126) {
        header[hlen++] = (uint8_t)((mask ? 0x80 : 0) | size);
    } else if (size <= 0xffff) {
        header[hlen++] = mask ? 0xfe : 126;
        header[hlen++] = (uint8_t)(size >> 8);
        header[hlen++] = (uint8_t)size;
    } else {
        header[hlen++] = mask ? 0xff : 127;
        for (int shift = 56; shift >= 0; shift -= 8) header[hlen++] = (uint8_t)((uint64_t)size >> shift);
    }
    if (!send_all(ws, header, hlen)) return false;
    if (!mask) return size == 0 || send_all(ws, data, size);
    unsigned char mask_bytes[4];
    if (RAND_bytes(mask_bytes, sizeof mask_bytes) != 1 || !send_all(ws, mask_bytes, sizeof mask_bytes)) return false;
    if (size == 0) return true;
    unsigned char *masked = (unsigned char *)malloc(size);
    if (!masked) return false;
    for (size_t i = 0; i < size; ++i) masked[i] = (unsigned char)(data[i] ^ mask_bytes[i % 4]);
    const bool ok = send_all(ws, masked, size);
    free(masked);
    return ok;
}

bool websock_send_text(WebSock *ws, StrView text) { return send_frame(ws, 0x1, (const uint8_t *)text.ptr, text.len); }

bool websock_send_close(WebSock *ws, uint16_t code, StrView reason) {
    Str payload = STR_INIT;
    str_push(&payload, (char)(code >> 8));
    str_push(&payload, (char)code);
    str_append(&payload, reason);
    const bool ok = send_frame(ws, 0x8, (const uint8_t *)payload.ptr, payload.len);
    str_free(&payload);
    return ok;
}

bool websock_receive_text(WebSock *ws, Str *text, Str *error) {
    if (text) str_clear(text);
    Str assembled = STR_INIT;
    unsigned char *payload = NULL;
    bool fragmented = false, ok = false;
    for (;;) {
        uint8_t header[2];
        if (!receive_exact(ws, header, sizeof header)) {
            set_error(error, "socket read failed");
            break;
        }
        const bool fin = (header[0] & 0x80) != 0;
        const uint8_t opcode = header[0] & 0x0f;
        const bool masked = (header[1] & 0x80) != 0;
        uint64_t size = header[1] & 0x7f;
        if (masked != ws->peer_frames_masked) {
            set_error(error, "WebSocket frame used the wrong masking mode");
            break;
        }
        if (size == 126) {
            uint8_t x[2];
            if (!receive_exact(ws, x, 2)) break;
            size = ((uint64_t)x[0] << 8) | x[1];
        } else if (size == 127) {
            uint8_t x[8];
            if (!receive_exact(ws, x, 8)) break;
            size = 0;
            for (int i = 0; i < 8; i++) size = (size << 8) | x[i];
        }
        if (size > MAX_MESSAGE) {
            set_error(error, "WebSocket message exceeds 8 MiB limit");
            break;
        }
        uint8_t mask[4] = {0, 0, 0, 0};
        if (masked && !receive_exact(ws, mask, sizeof mask)) break;
        free(payload);
        payload = (unsigned char *)malloc(size ? (size_t)size : 1);
        if (!payload) break;
        if (size && !receive_exact(ws, payload, (size_t)size)) break;
        for (size_t i = 0; i < (size_t)size; ++i) payload[i] ^= mask[i % 4];
        if (opcode == 0x8) {
            websock_send_close(ws, 1000, SV_LIT(""));
            set_error(error, "peer closed WebSocket");
            break;
        }
        if (opcode == 0x9) {
            if (!send_frame(ws, 0xA, payload, (size_t)size)) break;
            continue;
        }
        if (opcode == 0xA) continue;
        if (opcode != 0 && opcode != 0x1) {
            set_error(error, "unsupported WebSocket frame opcode");
            break;
        }
        if (opcode == 0x1 && fragmented) {
            set_error(error, "new data frame while fragmented message active");
            break;
        }
        str_append_n(&assembled, (const char *)payload, (size_t)size);
        if (assembled.len > MAX_MESSAGE) {
            set_error(error, "fragmented message exceeds 8 MiB limit");
            break;
        }
        fragmented = !fin;
        if (fin) {
            if (text) {
                str_free(text);
                *text = assembled;
                assembled = (Str)STR_INIT;
            }
            ok = true;
            break;
        }
    }
    free(payload);
    str_free(&assembled);
    return ok;
}

static int hex_digit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

void collab_query_value(StrView path, StrView key, Str *out) {
    str_clear(out);
    const size_t question = sv_find_char(path, '?', 0);
    if (question == SV_NPOS) return;
    const StrView query = sv_tail(path, question + 1);
    size_t pos = 0;
    while (pos <= query.len) {
        const size_t amp = sv_find_char(query, '&', pos);
        const StrView item = sv_make(query.ptr + pos, (amp == SV_NPOS ? query.len : amp) - pos);
        const size_t equals = sv_find_char(item, '=', 0);
        if (equals != SV_NPOS && sv_eq(sv_make(item.ptr, equals), key)) {
            for (size_t i = equals + 1; i < item.len; ++i) {
                if (item.ptr[i] == '+') {
                    str_push(out, ' ');
                } else if (item.ptr[i] == '%' && i + 2 < item.len) {
                    const int a = hex_digit(item.ptr[i + 1]), b = hex_digit(item.ptr[i + 2]);
                    if (a < 0 || b < 0) {
                        str_clear(out);
                        return;
                    }
                    str_push(out, (char)((a << 4) | b));
                    i += 2;
                } else {
                    str_push(out, item.ptr[i]);
                }
            }
            return;
        }
        if (amp == SV_NPOS) break;
        pos = amp + 1;
    }
}
