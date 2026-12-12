// Sockets, poll & co under -std=c17; must precede every system header.
#if !defined(_WIN32) && !defined(__EMSCRIPTEN__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif

#include "http_server.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/fs.h"
#include "base/mem.h"
#include "base/sort.h"
#include "base/thread.h"

#if !defined(__EMSCRIPTEN__) && !defined(_WIN32)
#define MEP_HTTP_POSIX 1
#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#else
#define MEP_HTTP_POSIX 0
#endif

struct HttpServer {
    Str root;
    int port;
    int listen_fd;
    AtomicInt running;
    AtomicInt requests;
    Thread thread;
    bool thread_started;
};

const char *http_content_type_for_path(StrView path) {
    // The suffix of the last component, as std::filesystem::path::extension
    // has it: none for a dotfile, "." through to the end otherwise.
    const size_t slash = sv_rfind_char(path, '/');
    const StrView name = slash == SV_NPOS ? path : sv_tail(path, slash + 1);
    const size_t dot = sv_rfind_char(name, '.');
    if (dot == SV_NPOS || dot == 0 || sv_eq_cstr(name, "..")) return "application/octet-stream";
    Str ext = str_from(sv_tail(name, dot));
    str_ascii_lower(&ext);
    static const char *const kTypes[][2] = {
        {".html", "text/html; charset=utf-8"}, {".htm", "text/html; charset=utf-8"},
        {".js", "text/javascript; charset=utf-8"}, {".mjs", "text/javascript; charset=utf-8"},
        {".css", "text/css; charset=utf-8"}, {".json", "application/json"}, {".map", "application/json"},
        {".txt", "text/plain; charset=utf-8"}, {".md", "text/plain; charset=utf-8"}, {".org", "text/plain; charset=utf-8"},
        {".svg", "image/svg+xml"}, {".png", "image/png"}, {".jpg", "image/jpeg"}, {".jpeg", "image/jpeg"},
        {".gif", "image/gif"}, {".bmp", "image/bmp"}, {".ico", "image/x-icon"}, {".webp", "image/webp"},
        {".wasm", "application/wasm"}, {".wav", "audio/wav"}, {".mp3", "audio/mpeg"}, {".mp4", "video/mp4"},
        {".woff", "font/woff"}, {".woff2", "font/woff2"}, {".ttf", "font/ttf"}, {".xml", "application/xml"},
        {".pdf", "application/pdf"},
    };
    const char *type = "application/octet-stream";
    for (size_t i = 0; i < sizeof kTypes / sizeof kTypes[0]; i++)
        if (sv_eq_cstr(str_view(&ext), kTypes[i][0])) {
            type = kTypes[i][1];
            break;
        }
    str_free(&ext);
    return type;
}

HttpServer *http_server_new(void) {
    HttpServer *s = (HttpServer *)xcalloc(1, sizeof *s);
    s->listen_fd = -1;
    return s;
}

void http_server_free(HttpServer *s) {
    if (!s) return;
    http_server_stop(s);
    str_free(&s->root);
    free(s);
}

int http_server_port(const HttpServer *s) { return s->port; }
const char *http_server_root(const HttpServer *s) { return str_cstr(&s->root); }
bool http_server_running(const HttpServer *s) { return atomic_int_load(&s->running) != 0; }
long http_server_request_count(const HttpServer *s) { return (long)atomic_int_load(&s->requests); }

#if !MEP_HTTP_POSIX

bool http_server_start(HttpServer *s, const char *root, int port, Str *error) {
    (void)s;
    (void)root;
    (void)port;
    if (error) str_set(error, SV_LIT("the built-in web server is not available in this build"));
    return false;
}
void http_server_stop(HttpServer *s) { (void)s; }

#else

static int hex_value(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return c - 'A' + 10;
}

// Decodes %XX escapes (and leaves everything else, including '+', alone).
static void percent_decode(StrView s, Str *out) {
    str_clear(out);
    for (size_t i = 0; i < s.len; i++) {
        if (s.ptr[i] == '%' && i + 2 < s.len && isxdigit((unsigned char)s.ptr[i + 1]) &&
            isxdigit((unsigned char)s.ptr[i + 2])) {
            str_push(out, (char)(hex_value(s.ptr[i + 1]) * 16 + hex_value(s.ptr[i + 2])));
            i += 2;
        } else {
            str_push(out, s.ptr[i]);
        }
    }
}

static void html_escape_into(Str *out, StrView s) {
    for (size_t i = 0; i < s.len; i++) {
        const char c = s.ptr[i];
        if (c == '&') str_append(out, SV_LIT("&amp;"));
        else if (c == '<') str_append(out, SV_LIT("&lt;"));
        else if (c == '>') str_append(out, SV_LIT("&gt;"));
        else if (c == '"') str_append(out, SV_LIT("&quot;"));
        else str_push(out, c);
    }
}

static void send_all(int fd, StrView data) {
    size_t sent = 0;
    while (sent < data.len) {
        const ssize_t n = send(fd, data.ptr + sent, data.len - sent, MSG_NOSIGNAL);
        if (n <= 0) return;
        sent += (size_t)n;
    }
}

static void respond(int fd, int status, const char *status_text, const char *content_type, StrView body, bool head_only,
                    const char *extra_headers) {
    Str head = STR_INIT;
    str_appendf(&head,
                "HTTP/1.1 %d %s\r\nContent-Type: %s\r\nContent-Length: %zu\r\nCache-Control: no-store\r\n"
                "Access-Control-Allow-Origin: *\r\n%sConnection: close\r\n\r\n",
                status, status_text, content_type, body.len, extra_headers ? extra_headers : "");
    send_all(fd, str_view(&head));
    str_free(&head);
    if (!head_only) send_all(fd, body);
}

static int name_cmp(const void *a, const void *b, void *ctx) {
    (void)ctx;
    return sv_cmp(str_view((const Str *)a), str_view((const Str *)b));
}

// A plain HTML listing of `dir`, linked relative to `url_path` (which ends in '/').
static void directory_listing(const char *dir, StrView url_path, Str *html) {
    StrList names = STRLIST_INIT;
    fs_list_dir(dir, &names);
    for (size_t i = 0; i < names.len; i++) {
        Str child = path_join(sv_from_cstr(dir), str_view(&names.items[i]));
        if (fs_is_dir(str_cstr(&child))) str_push(&names.items[i], '/');
        str_free(&child);
    }
    sort_stable(names.items, names.len, sizeof *names.items, name_cmp, NULL);
    str_set(html, SV_LIT("<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>Index of "));
    html_escape_into(html, url_path);
    str_append(html, SV_LIT("</title></head><body><h1>Index of "));
    html_escape_into(html, url_path);
    str_append(html, SV_LIT("</h1><ul>"));
    if (!sv_eq_cstr(url_path, "/")) str_append(html, SV_LIT("<li><a href=\"../\">../</a></li>"));
    for (size_t i = 0; i < names.len; i++) {
        str_append(html, SV_LIT("<li><a href=\""));
        html_escape_into(html, str_view(&names.items[i]));
        str_append(html, SV_LIT("\">"));
        html_escape_into(html, str_view(&names.items[i]));
        str_append(html, SV_LIT("</a></li>"));
    }
    str_append(html, SV_LIT("</ul></body></html>"));
    strlist_free(&names);
}

// The next space-separated token of `line` from `*pos` (as `>>` reads one).
static StrView next_token(StrView line, size_t *pos) {
    size_t i = *pos;
    while (i < line.len && isspace((unsigned char)line.ptr[i])) i++;
    const size_t start = i;
    while (i < line.len && !isspace((unsigned char)line.ptr[i])) i++;
    *pos = i;
    return sv_make(line.ptr + start, i - start);
}

typedef struct Conn {
    int fd;
    Str root;
} Conn;

// Reads one request head, answers it from the root, closes the socket.
static void handle_connection(void *arg) {
    Conn *c = (Conn *)arg;
    const int fd = c->fd;
    Str request = STR_INIT;
    char buf[4096];
    while (sv_find(str_view(&request), SV_LIT("\r\n\r\n"), 0) == SV_NPOS && request.len < 65536) {
        struct pollfd pfd;
        pfd.fd = fd;
        pfd.events = POLLIN;
        pfd.revents = 0;
        if (poll(&pfd, 1, 5000) != 1) break;
        const ssize_t n = recv(fd, buf, sizeof buf, 0);
        if (n <= 0) break;
        str_append_n(&request, buf, (size_t)n);
    }
    const size_t eol = sv_find(str_view(&request), SV_LIT("\r\n"), 0);
    const StrView first = eol == SV_NPOS ? str_view(&request) : sv_make(request.ptr, eol);
    size_t pos = 0;
    const StrView method = next_token(first, &pos);
    const StrView target = next_token(first, &pos);
    const bool head_only = sv_eq_cstr(method, "HEAD");
    Str url_path = STR_INIT, base = STR_INIT, wanted = STR_INIT, joined = STR_INIT, body = STR_INIT, extra = STR_INIT;
    if (method.len == 0 || target.len == 0 || target.ptr[0] != '/') {
        respond(fd, 400, "Bad Request", "text/plain; charset=utf-8", SV_LIT("bad request\n"), false, NULL);
    } else if (!sv_eq_cstr(method, "GET") && !head_only) {
        respond(fd, 405, "Method Not Allowed", "text/plain; charset=utf-8", SV_LIT("only GET and HEAD are served\n"), false,
                "Allow: GET, HEAD\r\n");
    } else {
        const size_t q = sv_find_any(target, "?#", 0);
        percent_decode(q == SV_NPOS ? target : sv_make(target.ptr, q), &url_path);
        // Confinement: the canonical target must sit under the canonical root.
        bool ok = fs_weakly_canonical(str_cstr(&c->root), &base);
        // root / url_path's relative part (its leading '/'s dropped).
        size_t rel = 0;
        while (rel < url_path.len && url_path.ptr[rel] == '/') rel++;
        str_set(&joined, str_view(&base));
        if (!joined.len || joined.ptr[joined.len - 1] != '/') str_push(&joined, '/');
        str_append(&joined, sv_tail(str_view(&url_path), rel));
        ok = ok && memchr(url_path.ptr, '\0', url_path.len) == NULL && fs_weakly_canonical(str_cstr(&joined), &wanted);
        const bool inside = ok && (sv_eq(str_view(&wanted), str_view(&base)) ||
                                   (wanted.len > base.len && memcmp(wanted.ptr, base.ptr, base.len) == 0 &&
                                    wanted.ptr[base.len] == '/'));
        if (!inside) {
            respond(fd, 403, "Forbidden", "text/plain; charset=utf-8", SV_LIT("forbidden\n"), head_only, NULL);
        } else if (fs_is_dir(str_cstr(&wanted))) {
            Str index = path_join(str_view(&wanted), SV_LIT("index.html"));
            if (url_path.ptr[url_path.len - 1] != '/') {
                // Relative links inside a directory page only resolve correctly from the slash form.
                str_appendf(&extra, "Location: %s/\r\n", str_cstr(&url_path));
                respond(fd, 301, "Moved Permanently", "text/plain; charset=utf-8", SV_LIT(""), head_only, str_cstr(&extra));
            } else if (fs_is_file(str_cstr(&index))) {
                fs_read_file(str_cstr(&index), &body);
                respond(fd, 200, "OK", "text/html; charset=utf-8", str_view(&body), head_only, NULL);
            } else {
                directory_listing(str_cstr(&wanted), str_view(&url_path), &body);
                respond(fd, 200, "OK", "text/html; charset=utf-8", str_view(&body), head_only, NULL);
            }
            str_free(&index);
        } else if (fs_is_file(str_cstr(&wanted))) {
            fs_read_file(str_cstr(&wanted), &body);
            respond(fd, 200, "OK", http_content_type_for_path(str_view(&wanted)), str_view(&body), head_only, NULL);
        } else {
            str_appendf(&body, "not found: %s\n", str_cstr(&url_path));
            respond(fd, 404, "Not Found", "text/plain; charset=utf-8", str_view(&body), head_only, NULL);
        }
    }
    shutdown(fd, SHUT_RDWR);
    close(fd);
    str_free(&request);
    str_free(&url_path);
    str_free(&base);
    str_free(&wanted);
    str_free(&joined);
    str_free(&body);
    str_free(&extra);
    str_free(&c->root);
    free(c);
}

static void accept_loop(void *arg) {
    HttpServer *s = (HttpServer *)arg;
    while (atomic_int_load(&s->running)) {
        struct pollfd pfd;
        pfd.fd = s->listen_fd;
        pfd.events = POLLIN;
        pfd.revents = 0;
        if (poll(&pfd, 1, 200) != 1) continue;  // wake regularly so stop is prompt
        const int client = accept(s->listen_fd, NULL, NULL);
        if (client < 0) continue;
        atomic_int_add(&s->requests, 1);
        // The root is copied: the worker may outlive this server.
        Conn *c = (Conn *)xmalloc(sizeof *c);
        c->fd = client;
        c->root = str_from(str_view(&s->root));
        Thread t;
        if (thread_start(&t, handle_connection, c)) {
            thread_detach(&t);
        } else {
            close(client);
            str_free(&c->root);
            free(c);
        }
    }
}

bool http_server_start(HttpServer *s, const char *root, int port, Str *error) {
    http_server_stop(s);
    Str canonical = STR_INIT;
    if (!fs_weakly_canonical(root, &canonical) || !fs_is_dir(str_cstr(&canonical))) {
        str_free(&canonical);
        if (error) {
            str_set(error, SV_LIT("not a directory: "));
            str_append_cstr(error, root);
        }
        return false;
    }
    const int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        str_free(&canonical);
        if (error) str_set(error, SV_LIT("cannot create a socket"));
        return false;
    }
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof addr);
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons((uint16_t)port);
    if (bind(fd, (struct sockaddr *)&addr, sizeof addr) != 0 || listen(fd, 64) != 0) {
        close(fd);
        str_free(&canonical);
        if (error) {
            str_clear(error);
            str_appendf(error, "cannot listen on 127.0.0.1:%d (in use?)", port);
        }
        return false;
    }
    socklen_t len = sizeof addr;
    getsockname(fd, (struct sockaddr *)&addr, &len);
    str_free(&s->root);
    s->root = canonical;
    s->port = ntohs(addr.sin_port);
    s->listen_fd = fd;
    atomic_int_store(&s->running, 1);
    s->thread_started = thread_start(&s->thread, accept_loop, s);
    return true;
}

void http_server_stop(HttpServer *s) {
    int64_t expected = 1;
    if (!atomic_int_cas(&s->running, &expected, 0)) return;
    if (s->thread_started) thread_join(&s->thread);
    s->thread_started = false;
    if (s->listen_fd >= 0) close(s->listen_fd);
    s->listen_fd = -1;
    s->port = 0;
}

#endif
