// Sockets, posix_spawnp & co under -std=c17; must precede every system header.
#if !defined(_WIN32) && !defined(__EMSCRIPTEN__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif

#include "http_client.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/fs.h"
#include "base/thread.h"
#include "url_util.h"

#if !defined(__EMSCRIPTEN__) && !defined(_WIN32)
#define MEP_HTTP_POSIX 1
#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <spawn.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>
extern char **environ;
#else
#define MEP_HTTP_POSIX 0
#endif

void http_reply_init(HttpReply *r) {
    memset(r, 0, sizeof *r);
    strmap_init(&r->headers, sizeof(Str));
}

static void free_headers(StrMap *m) {
    for (size_t i = 0; i < strmap_len(m); i++) str_free((Str *)strmap_value_at(m, i));
    strmap_clear(m);
}

void http_reply_free(HttpReply *r) {
    str_free(&r->status_text);
    str_free(&r->url);
    free_headers(&r->headers);
    strmap_free(&r->headers);
    str_free(&r->body);
    str_free(&r->error);
}

// Back to a fresh, empty reply (keeping the buffers).
static void reply_reset(HttpReply *r) {
    r->ok = false;
    r->status = 0;
    str_clear(&r->status_text);
    str_clear(&r->url);
    free_headers(&r->headers);
    str_clear(&r->body);
    str_clear(&r->error);
}

const Str *http_reply_header(const HttpReply *r, StrView name) { return (const Str *)strmap_get(&r->headers, name); }

static StrView trim(StrView s) {
    size_t a = 0, z = s.len;
    while (a < z && isspace((unsigned char)s.ptr[a])) a++;
    while (z > a && isspace((unsigned char)s.ptr[z - 1])) z--;
    return sv_make(s.ptr + a, z - a);
}

void http_reply_content_type(const HttpReply *r, Str *out) {
    str_clear(out);
    const Str *v = http_reply_header(r, SV_LIT("content-type"));
    if (!v) return;
    const size_t semi = sv_find_char(str_view(v), ';', 0);
    StrView type = semi == SV_NPOS ? str_view(v) : sv_make(v->ptr, semi);
    while (type.len && isspace((unsigned char)type.ptr[type.len - 1])) type.len--;
    str_set(out, type);
    str_ascii_lower(out);
}

static void set_header(HttpReply *r, StrView name, StrView value) {
    Str key = str_from(trim(name));
    str_ascii_lower(&key);
    bool added = false;
    Str *slot = (Str *)strmap_put(&r->headers, str_view(&key), &added);
    str_set(slot, trim(value));
    str_free(&key);
}

// Splits a raw HTTP/1.x response into status line, headers and (de-chunked)
// body. False when `raw` doesn't start with a parseable status line and
// header block.
static bool parse_raw_response(StrView raw, HttpReply *out) {
    const size_t head_end = sv_find(raw, SV_LIT("\r\n\r\n"), 0);
    if (head_end == SV_NPOS || !sv_starts_with(raw, SV_LIT("HTTP/"))) return false;
    const StrView head = sv_make(raw.ptr, head_end);
    size_t pos = 0;
    bool first = true;
    while (pos <= head.len) {
        size_t nl = sv_find_char(head, '\n', pos);
        if (nl == SV_NPOS) nl = head.len;
        StrView line = sv_make(head.ptr + pos, nl - pos);
        const bool at_end = nl >= head.len;
        pos = nl + 1;
        if (line.len && line.ptr[line.len - 1] == '\r') line.len--;
        if (first) {
            first = false;
            const size_t sp1 = sv_find_char(line, ' ', 0);
            if (sp1 == SV_NPOS) return false;
            const size_t sp2 = sv_find_char(line, ' ', sp1 + 1);
            Str code = str_from(sp2 == SV_NPOS ? sv_tail(line, sp1 + 1) : sv_make(line.ptr + sp1 + 1, sp2 - sp1 - 1));
            out->status = atoi(str_cstr(&code));
            str_free(&code);
            str_set(&out->status_text, sp2 == SV_NPOS ? SV_LIT("") : sv_tail(line, sp2 + 1));
        } else {
            const size_t colon = sv_find_char(line, ':', 0);
            if (colon != SV_NPOS) set_header(out, sv_make(line.ptr, colon), sv_tail(line, colon + 1));
        }
        if (at_end) break;
    }
    const StrView body = sv_tail(raw, head_end + 4);
    const Str *te = http_reply_header(out, SV_LIT("transfer-encoding"));
    bool chunked = false;
    if (te) {
        Str lower = str_from(str_view(te));
        str_ascii_lower(&lower);
        chunked = sv_find(str_view(&lower), SV_LIT("chunked"), 0) != SV_NPOS;
        str_free(&lower);
    }
    str_clear(&out->body);
    if (chunked) {
        size_t p = 0;
        while (p < body.len) {
            const size_t eol = sv_find(body, SV_LIT("\r\n"), p);
            if (eol == SV_NPOS) break;
            Str size_text = str_from(sv_make(body.ptr + p, eol - p));
            const size_t size = strtoul(str_cstr(&size_text), NULL, 16);
            str_free(&size_text);
            if (size == 0) break;
            p = eol + 2;
            if (size > body.len - p) {
                str_append(&out->body, sv_tail(body, p));
                break;
            }
            str_append(&out->body, sv_make(body.ptr + p, size));
            p += size + 2;
        }
    } else {
        str_set(&out->body, body);
        const Str *cl = http_reply_header(out, SV_LIT("content-length"));
        if (cl) {
            const size_t n = strtoul(str_cstr(cl), NULL, 10);
            if (n < out->body.len) str_truncate(&out->body, n);
        }
    }
    return true;
}

#if MEP_HTTP_POSIX

// Milliseconds left until `deadline` (time_monotonic_ns), clamped at zero.
static int ms_left(int64_t deadline) {
    const int64_t left = (deadline - time_monotonic_ns()) / 1000000;
    return left < 0 ? 0 : (int)left;
}

// One plain-HTTP exchange over a fresh socket (`ok`/`error` set here).
static void plain_get(const UrlParts *u, int64_t deadline, HttpReply *out) {
    const int port = u->port ? u->port : 80;
    struct addrinfo hints;
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    struct addrinfo *res = NULL;
    char port_text[16];
    snprintf(port_text, sizeof port_text, "%d", port);
    if (getaddrinfo(str_cstr(&u->host), port_text, &hints, &res) != 0 || !res) {
        str_set(&out->error, SV_LIT("cannot resolve host "));
        str_append(&out->error, str_view(&u->host));
        return;
    }
    int fd = -1;
    for (struct addrinfo *ai = res; ai; ai = ai->ai_next) {
        fd = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (fd < 0) continue;
        const int flags = fcntl(fd, F_GETFL, 0);
        fcntl(fd, F_SETFL, flags | O_NONBLOCK);
        int rc = connect(fd, ai->ai_addr, ai->ai_addrlen);
        if (rc != 0 && errno == EINPROGRESS) {
            struct pollfd pfd = {fd, POLLOUT, 0};
            if (poll(&pfd, 1, ms_left(deadline)) == 1) {
                int err = 0;
                socklen_t len = sizeof err;
                getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &len);
                rc = err == 0 ? 0 : -1;
            } else {
                rc = -1;
            }
        }
        if (rc == 0) break;
        close(fd);
        fd = -1;
    }
    freeaddrinfo(res);
    Str host_port = STR_INIT;
    url_host_with_port(&host_port, u);
    if (fd < 0) {
        str_set(&out->error, SV_LIT("cannot connect to "));
        str_append(&out->error, str_view(&host_port));
        str_free(&host_port);
        return;
    }
    Str request = STR_INIT;
    str_appendf(&request,
                "GET %s%s HTTP/1.1\r\nHost: %s\r\nUser-Agent: mep-browser/1.0\r\nAccept: */*\r\nAccept-Encoding: "
                "identity\r\nConnection: close\r\n\r\n",
                str_cstr(&u->path), str_cstr(&u->query), str_cstr(&host_port));
    str_free(&host_port);
    size_t sent = 0;
    while (sent < request.len) {
        struct pollfd pfd = {fd, POLLOUT, 0};
        if (poll(&pfd, 1, ms_left(deadline)) != 1) break;
        const ssize_t n = send(fd, request.ptr + sent, request.len - sent, MSG_NOSIGNAL);
        if (n <= 0) break;
        sent += (size_t)n;
    }
    const bool sent_all = sent >= request.len;
    str_free(&request);
    if (!sent_all) {
        close(fd);
        str_set(&out->error, SV_LIT("failed sending the request"));
        return;
    }
    Str raw = STR_INIT;
    char buf[16384];
    bool timed_out = false;
    for (;;) {
        struct pollfd pfd = {fd, POLLIN, 0};
        if (poll(&pfd, 1, ms_left(deadline)) != 1) {
            timed_out = true;
            break;
        }
        const ssize_t n = recv(fd, buf, sizeof buf, 0);
        if (n == 0) break;
        if (n < 0) {
            if (errno == EAGAIN || errno == EINTR) continue;
            break;
        }
        str_append_n(&raw, buf, (size_t)n);
    }
    close(fd);
    if (!parse_raw_response(str_view(&raw), out)) str_set(&out->error, timed_out ? SV_LIT("timed out") : SV_LIT("malformed response"));
    else out->ok = true;
    str_free(&raw);
}

// GET through a `curl` subprocess (TLS, redirects, decompression are
// curl's job).
static void curl_get(const char *url, int timeout_ms, HttpReply *out) {
    char head_path[] = "/tmp/mep-http-head-XXXXXX";
    char body_path[] = "/tmp/mep-http-body-XXXXXX";
    const int hfd = mkstemp(head_path);
    const int bfd = mkstemp(body_path);
    if (hfd < 0 || bfd < 0) {
        str_set(&out->error, SV_LIT("cannot create temp files"));
        return;
    }
    close(hfd);
    close(bfd);
    char max_time[16];
    snprintf(max_time, sizeof max_time, "%d", timeout_ms / 1000 > 1 ? timeout_ms / 1000 : 1);
    char *argv[] = {"curl", "-sS", "-L", "--max-time", max_time, "-D", head_path, "-o", body_path, "--", (char *)url, NULL};
    pid_t pid = 0;
    const int rc = posix_spawnp(&pid, "curl", NULL, NULL, argv, environ);
    int status = 0;
    if (rc != 0 || waitpid(pid, &status, 0) < 0 || !WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        if (rc != 0) {
            str_set(&out->error, SV_LIT("curl is not available for https:// URLs"));
        } else {
            str_set(&out->error, SV_LIT("curl failed for "));
            str_append_cstr(&out->error, url);
        }
    } else {
        Str headers = STR_INIT, bytes = STR_INIT, block = STR_INIT;
        fs_read_file(head_path, &headers);
        fs_read_file(body_path, &bytes);
        // With -L, -D holds one header block per hop; the last one is the real response.
        size_t last = SV_NPOS;
        for (size_t p = 0; (p = sv_find(str_view(&headers), SV_LIT("HTTP/"), p)) != SV_NPOS; p++) last = p;
        if (last != SV_NPOS) str_set(&block, sv_tail(str_view(&headers), last));
        if (sv_find(str_view(&block), SV_LIT("\r\n\r\n"), 0) == SV_NPOS) str_append(&block, SV_LIT("\r\n\r\n"));
        HttpReply parsed;
        http_reply_init(&parsed);
        if (parse_raw_response(str_view(&block), &parsed)) {
            // Everything but the URL (the C++ dropped it here: a fresh
            // response has none, so an https:// page lost its own address).
            out->status = parsed.status;
            str_set(&out->status_text, str_view(&parsed.status_text));
            free_headers(&out->headers);
            for (size_t i = 0; i < strmap_len(&parsed.headers); i++) {
                const StrView k = strmap_key_at(&parsed.headers, i);
                if (sv_eq_cstr(k, "transfer-encoding")) continue;
                set_header(out, k, str_view((const Str *)strmap_value_at(&parsed.headers, i)));
            }
            str_free(&out->body);
            out->body = bytes;
            bytes = (Str)STR_INIT;
            out->ok = true;
        } else {
            str_set(&out->error, SV_LIT("malformed response"));
        }
        http_reply_free(&parsed);
        str_free(&headers);
        str_free(&bytes);
        str_free(&block);
    }
    unlink(head_path);
    unlink(body_path);
}

#endif

void http_get(const char *url, int timeout_ms, HttpReply *out) {
    reply_reset(out);
    str_set(&out->url, sv_from_cstr(url));
#if !MEP_HTTP_POSIX
    (void)timeout_ms;
    str_set(&out->error, SV_LIT("network requests are not available in this build"));
#else
    const int64_t deadline = time_monotonic_ns() + (int64_t)timeout_ms * 1000000;
    Str current = str_from_cstr(url);
    for (int hop = 0; hop < 6; hop++) {
        UrlParts u = url_parse(str_view(&current));
        // Like a browser, "." and ".." segments are resolved before the
        // request is made; a server only ever sees a normalized path.
        if (u.valid) {
            Str normalized = url_remove_dot_segments(str_view(&u.path));
            str_free(&u.path);
            u.path = normalized;
        }
        if (!u.valid || (!sv_eq_cstr(str_view(&u.scheme), "http") && !sv_eq_cstr(str_view(&u.scheme), "https"))) {
            str_set(&out->error, SV_LIT("not an http(s) URL: "));
            str_append(&out->error, str_view(&current));
            url_parts_free(&u);
            str_free(&current);
            return;
        }
        reply_reset(out);
        str_set(&out->url, str_view(&current));
        if (sv_eq_cstr(str_view(&u.scheme), "https")) {
            curl_get(str_cstr(&current), ms_left(deadline), out);  // curl follows redirects itself
            url_parts_free(&u);
            str_free(&current);
            return;
        }
        plain_get(&u, deadline, out);
        url_parts_free(&u);
        if (!out->ok) {
            str_free(&current);
            return;
        }
        const Str *loc = http_reply_header(out, SV_LIT("location"));
        if (out->status >= 300 && out->status < 400 && loc && loc->len) {
            Str next = url_resolve(str_view(&current), str_view(loc));
            str_free(&current);
            current = next;
            continue;
        }
        str_free(&current);
        return;
    }
    str_free(&current);
    out->ok = false;
    str_set(&out->error, SV_LIT("too many redirects"));
#endif
}
