// mep's own IMAP connections, pooled per account (mail_imap.h).

// Must precede every system header: getaddrinfo & co under -std=c17.
#if !defined(_WIN32) && !defined(__EMSCRIPTEN__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE
#endif

#include "mail_imap.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/map.h"
#include "base/mem.h"
#include "base/thread.h"
#include "mail.h"
#include "mail_crypto.h"  // mail_wipe

#if defined(MEP_MAIL_NATIVE_IMAP)
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <openssl/err.h>
#include <openssl/ssl.h>
#include <openssl/x509v3.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#if !defined(MEP_MAIL_NATIVE_IMAP)

bool mail_native_imap_available(void) { return false; }

bool mail_run_imap_native(const MailLogin *s, const MailImapStep *steps, size_t n, bool traced,
                          const MailCancel *cancel, int timeout_ms, MailImapResult *r) {
    (void)s;
    (void)steps;
    (void)n;
    (void)traced;
    (void)cancel;
    (void)timeout_ms;
    (void)r;
    return false;
}

void mail_close_imap_connections(void) {}

#else

#define NPOS SV_NPOS
#define NS_PER_MS 1000000LL
#define IDLE_MAX_NS (10LL * 60 * 1000 * NS_PER_MS)  // a pooled connection idle longer is dropped, not reused
#define POOL_MAX 4                                    // idle connections kept per account
#define CONNECT_TIMEOUT_MS 20000                      // curl's connect-timeout

static StrView sv_of(const Str *s) { return sv_make(s->ptr ? s->ptr : "", s->len); }

typedef enum Io { IO_OK, IO_FAILED, IO_CANCELLED, IO_TIMED_OUT } Io;

typedef struct Deadline {
    int64_t at;  // monotonic ns
    const MailCancel *cancel;
} Deadline;

static Io deadline_check(const Deadline *d) {
    if (mail_cancel_requested(d->cancel)) return IO_CANCELLED;
    if (time_monotonic_ns() > d->at) return IO_TIMED_OUT;
    return IO_OK;
}

static bool starts_with_i(StrView s, const char *prefix) {
    const size_t n = strlen(prefix);
    if (s.len < n) return false;
    for (size_t i = 0; i < n; i++) {
        const char a = s.ptr[i], b = prefix[i];
        const char la = (char)(a >= 'A' && a <= 'Z' ? a + 32 : a), lb = (char)(b >= 'A' && b <= 'Z' ? b + 32 : b);
        if (la != lb) return false;
    }
    return true;
}

// The status of a tagged reply line: "OK ...", "NO ...", "BAD ...".
static Str status_of(StrView line, StrView tag) {
    StrView rest = sv_tail(line, tag.len + 1);
    while (rest.len && (rest.ptr[rest.len - 1] == '\r' || rest.ptr[rest.len - 1] == '\n')) rest.len--;
    return str_from(rest);
}

// "* 12 EXISTS" -> (12, "exists"); otherwise kind empty.
static void untagged_number(StrView resp, uint32_t *n, Str *kind) {
    str_clear(kind);
    if (resp.len < 4 || resp.ptr[0] != '*' || resp.ptr[1] != ' ') return;
    size_t i = 2;
    uint32_t v = 0;
    bool digits = false;
    while (i < resp.len && resp.ptr[i] >= '0' && resp.ptr[i] <= '9') {
        v = v * 10 + (uint32_t)(resp.ptr[i] - '0');
        digits = true;
        i++;
    }
    if (!digits || i >= resp.len || resp.ptr[i] != ' ') return;
    size_t e = i + 1;
    while (e < resp.len && resp.ptr[e] != ' ' && resp.ptr[e] != '\r' && resp.ptr[e] != '\n') e++;
    *n = v;
    Str k = mail_lower(sv_make(resp.ptr + i + 1, e - i - 1));
    str_set(kind, sv_of(&k));
    str_free(&k);
}

typedef struct Conn {
    Str selected;        // raw mailbox name the server has selected ("" = none)
    MailSelectInfo sel;  // ... its counts, kept current from untagged EXISTS / EXPUNGE
    int64_t last_used;
    bool dead;
    int fd;
    SSL_CTX *ctx;
    SSL *ssl;
    Str in;  // received, not yet consumed
    int next_tag;
    Str caps;
} Conn;

static Conn *conn_new(void) {
    Conn *c = xcalloc(1, sizeof(Conn));
    c->fd = -1;
    c->next_tag = 1;
    return c;
}

static void conn_close(Conn *c) {
    if (c->ssl) {
        SSL_free(c->ssl);
        c->ssl = NULL;
    }
    if (c->ctx) {
        SSL_CTX_free(c->ctx);
        c->ctx = NULL;
    }
    if (c->fd >= 0) {
        close(c->fd);
        c->fd = -1;
    }
    c->dead = true;
}

static void conn_free(Conn *c) {
    if (!c) return;
    conn_close(c);
    str_free(&c->selected);
    str_free(&c->in);
    str_free(&c->caps);
    free(c);
}

static bool has_cap(const Conn *c, const char *cap) {
    Str want = str_from_cstr(" ");
    str_append_cstr(&want, cap);
    str_push(&want, ' ');
    const bool ok = sv_find(sv_of(&c->caps), sv_of(&want), 0) != NPOS;
    str_free(&want);
    return ok;
}

static Str next_tag(Conn *c) { return str_printf("M%03d", c->next_tag++); }

static void track(Conn *c, StrView resp) {
    if (c->selected.len == 0) return;
    uint32_t n = 0;
    Str kind = STR_INIT;
    untagged_number(resp, &n, &kind);
    if (sv_eq_cstr(sv_of(&kind), "exists")) c->sel.exists = n;
    else if (sv_eq_cstr(sv_of(&kind), "expunge") && c->sel.exists > 0) c->sel.exists--;
    str_free(&kind);
}

static bool wait_fd(int fd, short events, int ms) {
    struct pollfd p = {fd, events, 0};
    return poll(&p, 1, ms) > 0;
}

static void set_err(Str *error, const char *msg) { str_set(error, sv_from_cstr(msg)); }

static bool conn_connect(Conn *c, StrView host, int port, const Deadline *d, Str *error) {
    struct addrinfo hints;
    memset(&hints, 0, sizeof(hints));
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_family = AF_UNSPEC;
    struct addrinfo *addrs = NULL;
    Str h = str_from(host);
    char port_s[16];
    snprintf(port_s, sizeof(port_s), "%d", port);
    const int gai = getaddrinfo(str_cstr(&h), port_s, &hints, &addrs);
    str_free(&h);
    if (gai != 0 || !addrs) {
        str_set(error, SV_LIT("cannot resolve "));
        str_append(error, host);
        str_append_cstr(error, " (offline?)");
        return false;
    }
    const int64_t limit = time_monotonic_ns() + CONNECT_TIMEOUT_MS * NS_PER_MS;
    const int64_t connect_by = d->at < limit ? d->at : limit;
    for (struct addrinfo *it = addrs; it && c->fd < 0; it = it->ai_next) {
        const int fd = socket(it->ai_family, it->ai_socktype, it->ai_protocol);
        if (fd < 0) continue;
        fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
        fcntl(fd, F_SETFD, FD_CLOEXEC);
#if defined(__APPLE__)
        int one = 1;
        setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif
        bool ok = connect(fd, it->ai_addr, it->ai_addrlen) == 0;
        if (!ok && errno == EINPROGRESS) {
            while (!ok && time_monotonic_ns() < connect_by && deadline_check(d) == IO_OK) {
                if (!wait_fd(fd, POLLOUT, 100)) continue;
                int err = 0;
                socklen_t len = sizeof(err);
                getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &len);
                if (err != 0) break;
                ok = true;
            }
        }
        if (ok) c->fd = fd;
        else close(fd);
    }
    freeaddrinfo(addrs);
    if (c->fd < 0) {
        set_err(error, deadline_check(d) == IO_CANCELLED ? "cancelled"
                                                         : "cannot connect to the mail server (offline, or blocked port?)");
        return false;
    }
    return true;
}

static bool conn_handshake(Conn *c, StrView host, const Deadline *d, Str *error) {
    c->ctx = SSL_CTX_new(TLS_client_method());
    if (!c->ctx || SSL_CTX_set_default_verify_paths(c->ctx) != 1) {
        set_err(error, "TLS handshake failed (no trust store)");
        return false;
    }
    SSL_CTX_set_min_proto_version(c->ctx, TLS1_2_VERSION);
    SSL_CTX_set_verify(c->ctx, SSL_VERIFY_PEER, NULL);
    c->ssl = SSL_new(c->ctx);
    Str h = str_from(host);
    const bool named =
        c->ssl && SSL_set_tlsext_host_name(c->ssl, str_cstr(&h)) == 1 && SSL_set1_host(c->ssl, str_cstr(&h)) == 1;
    str_free(&h);
    if (!named || SSL_set_fd(c->ssl, c->fd) != 1) {
        set_err(error, "TLS handshake failed");
        return false;
    }
    for (;;) {
        const Io chk = deadline_check(d);
        if (chk != IO_OK) {
            set_err(error, chk == IO_CANCELLED ? "cancelled" : "the mail server timed out");
            return false;
        }
        ERR_clear_error();
        const int rc = SSL_connect(c->ssl);
        if (rc == 1) break;
        const int e = SSL_get_error(c->ssl, rc);
        if (e == SSL_ERROR_WANT_READ) wait_fd(c->fd, POLLIN, 100);
        else if (e == SSL_ERROR_WANT_WRITE) wait_fd(c->fd, POLLOUT, 100);
        else {
            set_err(error, SSL_get_verify_result(c->ssl) != X509_V_OK ? "the server's certificate could not be verified"
                                                                      : "TLS handshake failed");
            return false;
        }
    }
    if (SSL_get_verify_result(c->ssl) != X509_V_OK) {
        set_err(error, "the server's certificate could not be verified");
        return false;
    }
    return true;
}

static Io conn_write(Conn *c, StrView data, const Deadline *d) {
    size_t off = 0;
    while (off < data.len) {
        const Io chk = deadline_check(d);
        if (chk != IO_OK) return chk;
        const size_t left = data.len - off;
        if (c->ssl) {
            ERR_clear_error();
            const int n = SSL_write(c->ssl, data.ptr + off, (int)(left < (1u << 20) ? left : (1u << 20)));
            if (n > 0) {
                off += (size_t)n;
                continue;
            }
            const int e = SSL_get_error(c->ssl, n);
            if (e == SSL_ERROR_WANT_WRITE) wait_fd(c->fd, POLLOUT, 100);
            else if (e == SSL_ERROR_WANT_READ) wait_fd(c->fd, POLLIN, 100);
            else return IO_FAILED;
        } else {
#if defined(MSG_NOSIGNAL)
            const ssize_t n = send(c->fd, data.ptr + off, left, MSG_NOSIGNAL);
#else
            const ssize_t n = send(c->fd, data.ptr + off, left, 0);
#endif
            if (n > 0) {
                off += (size_t)n;
                continue;
            }
            if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) wait_fd(c->fd, POLLOUT, 100);
            else return IO_FAILED;
        }
    }
    return IO_OK;
}

// Reads at least one chunk into `in` (waiting for it, unless `once`
// and nothing is there).
static Io conn_fill(Conn *c, const Deadline *d, bool once) {
    char buf[65536];
    for (;;) {
        const Io chk = deadline_check(d);
        if (chk != IO_OK) return chk;
        if (c->ssl) {
            ERR_clear_error();
            const int n = SSL_read(c->ssl, buf, (int)sizeof(buf));
            if (n > 0) {
                str_append_n(&c->in, buf, (size_t)n);
                return IO_OK;
            }
            const int e = SSL_get_error(c->ssl, n);
            if (e == SSL_ERROR_WANT_READ || e == SSL_ERROR_WANT_WRITE) {
                if (once) return IO_OK;
                wait_fd(c->fd, (short)(e == SSL_ERROR_WANT_READ ? POLLIN : POLLOUT), 100);
                continue;
            }
            return IO_FAILED;
        }
        const ssize_t n = recv(c->fd, buf, sizeof(buf), 0);
        if (n > 0) {
            str_append_n(&c->in, buf, (size_t)n);
            return IO_OK;
        }
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) {
            if (once) return IO_OK;
            wait_fd(c->fd, POLLIN, 100);
            continue;
        }
        return IO_FAILED;
    }
}

// One whole response -- its first line through any {n} literals and
// the lines after them -- taken from `in` when it is all there.
static bool take_response(Conn *c, Str *out) {
    const StrView in = sv_of(&c->in);
    size_t pos = 0;
    for (;;) {
        const size_t nl = sv_find_char(in, '\n', pos);
        if (nl == NPOS) return false;
        size_t end = nl;
        if (end > pos && in.ptr[end - 1] == '\r') end--;
        size_t literal = 0;
        bool has_literal = false;
        if (end > pos && in.ptr[end - 1] == '}') {
            size_t open = NPOS;
            for (size_t k = end - 1; k > 0; k--) {
                if (in.ptr[k - 1] == '{') {
                    open = k - 1;
                    break;
                }
            }
            if (open != NPOS && open >= pos) {
                StrView num = sv_make(in.ptr + open + 1, end - 1 - open - 1);
                if (num.len && num.ptr[num.len - 1] == '+') num.len--;
                bool digits = num.len != 0 && num.len < 12;
                for (size_t k = 0; k < num.len; k++) digits = digits && num.ptr[k] >= '0' && num.ptr[k] <= '9';
                if (digits) {
                    has_literal = true;
                    char tmp[16];
                    memcpy(tmp, num.ptr, num.len);
                    tmp[num.len] = '\0';
                    literal = (size_t)strtoull(tmp, NULL, 10);
                }
            }
        }
        pos = nl + 1;
        if (!has_literal) {
            str_set(out, sv_make(in.ptr, pos));
            str_erase(&c->in, 0, pos);
            return true;
        }
        if (in.len < pos + literal) return false;
        pos += literal;
    }
}

static Io conn_read_response(Conn *c, const Deadline *d, Str *out) {
    while (!take_response(c, out)) {
        const Io io = conn_fill(c, d, false);
        if (io != IO_OK) {
            c->dead = true;
            return io;
        }
    }
    return IO_OK;
}

static bool starts_with_tag(StrView resp, const Str *tag) {
    return resp.len > tag->len && memcmp(resp.ptr, tag->ptr, tag->len) == 0 && resp.ptr[tag->len] == ' ';
}

// Sends `cmd` under a fresh tag and reads everything up to its tagged
// reply into `*received`; `*status` is that reply ("OK ...").
static Io conn_command(Conn *c, StrView cmd, const Deadline *d, Str *tag, Str *received, Str *status) {
    Str t = next_tag(c);
    str_free(tag);
    *tag = t;
    Str line = str_from(sv_of(tag));
    str_push(&line, ' ');
    str_append(&line, cmd);
    str_append_cstr(&line, "\r\n");
    Io io = conn_write(c, sv_of(&line), d);
    str_free(&line);
    Str resp = STR_INIT;
    while (io == IO_OK) {
        io = conn_read_response(c, d, &resp);
        if (io != IO_OK) break;
        if (resp.ptr[0] == '+') {
            io = conn_write(c, SV_LIT("\r\n"), d);  // nothing here sends literals; do not hang on one
            continue;
        }
        str_append(received, sv_of(&resp));
        if (starts_with_tag(sv_of(&resp), tag)) {
            Str st = status_of(sv_of(&resp), sv_of(tag));
            str_free(status);
            *status = st;
            str_free(&resp);
            return IO_OK;
        }
        track(c, sv_of(&resp));
    }
    str_free(&resp);
    c->dead = true;  // mid-command: the stream is out of step now
    return io;
}

// TCP, TLS (or STARTTLS), greeting and capabilities. `*tls_failed`:
// the handshake or the certificate check was what failed.
static bool conn_open(Conn *c, const MailAccount *a, const Deadline *d, Str *error, bool *tls_failed) {
    *tls_failed = false;
    if (!conn_connect(c, sv_of(&a->imap_host), a->imap_port, d, error)) return false;
    const bool implicit_tls = !a->insecure && a->imap_port != 143;
    if (implicit_tls && !conn_handshake(c, sv_of(&a->imap_host), d, error)) {
        *tls_failed = true;
        return false;
    }
    Str greeting = STR_INIT;
    if (conn_read_response(c, d, &greeting) != IO_OK) {
        set_err(error, "the connection broke");
        str_free(&greeting);
        return false;
    }
    if (starts_with_i(sv_of(&greeting), "* BYE")) {
        Str why = mail_trim(sv_tail(sv_of(&greeting), 5));
        str_set(error, SV_LIT("the server refused the connection: "));
        str_append(error, sv_of(&why));
        str_free(&why);
        str_free(&greeting);
        return false;
    }
    str_free(&greeting);
    Str tag = STR_INIT, received = STR_INIT, status = STR_INIT;
    bool ok = true;
    if (!a->insecure && !implicit_tls) {
        // Port 143: STARTTLS, required (curl's ssl-reqd).
        if (conn_command(c, SV_LIT("STARTTLS"), d, &tag, &received, &status) != IO_OK ||
            !starts_with_i(sv_of(&status), "OK")) {
            set_err(error, "the server does not offer STARTTLS");
            ok = false;
        } else if (!conn_handshake(c, sv_of(&a->imap_host), d, error)) {
            *tls_failed = true;
            ok = false;
        }
        str_clear(&received);
    }
    if (ok) {
        if (conn_command(c, SV_LIT("CAPABILITY"), d, &tag, &received, &status) != IO_OK ||
            !starts_with_i(sv_of(&status), "OK")) {
            set_err(error, "the connection broke");
            ok = false;
        } else {
            Str lower = mail_lower(sv_of(&received));
            str_set(&c->caps, SV_LIT(" "));
            str_append(&c->caps, sv_of(&lower));
            str_push(&c->caps, ' ');
            str_free(&lower);
        }
    }
    str_free(&tag);
    str_free(&received);
    str_free(&status);
    return ok;
}

// `*io` tells a broken connection (Failed) from a refused login (Ok).
static bool conn_login(Conn *c, const MailLogin *s, const Deadline *d, Str *error, Io *io) {
    const MailAccount *a = &s->account;
    const StrView login = mail_account_login(a);
    Str cmd = STR_INIT, ir = STR_INIT;
    if (mail_account_uses_oauth(a)) {
        const bool bearer = !has_cap(c, "auth=xoauth2") && has_cap(c, "auth=oauthbearer");
        Str raw = STR_INIT;
        if (bearer) {
            str_set(&cmd, SV_LIT("AUTHENTICATE OAUTHBEARER"));
            str_set(&raw, SV_LIT("n,a="));
            str_append(&raw, login);
            str_append_cstr(&raw, ",\x01" "auth=Bearer ");
        } else {
            str_set(&cmd, SV_LIT("AUTHENTICATE XOAUTH2"));
            str_set(&raw, SV_LIT("user="));
            str_append(&raw, login);
            str_append_cstr(&raw, "\x01" "auth=Bearer ");
        }
        str_append(&raw, sv_of(&s->secret));
        str_append_cstr(&raw, "\x01\x01");
        ir = mail_base64_encode(sv_of(&raw), 0);
        mail_wipe(&raw);
        str_free(&raw);
    } else if (has_cap(c, "auth=plain") || has_cap(c, "logindisabled")) {
        str_set(&cmd, SV_LIT("AUTHENTICATE PLAIN"));
        Str raw = STR_INIT;
        str_push(&raw, '\0');
        str_append(&raw, login);
        str_push(&raw, '\0');
        str_append(&raw, sv_of(&s->secret));
        ir = mail_base64_encode(sv_of(&raw), 0);
        mail_wipe(&raw);
        str_free(&raw);
    } else {
        Str ql = mail_imap_quote(login), qs = mail_imap_quote(sv_of(&s->secret));
        str_set(&cmd, SV_LIT("LOGIN "));
        str_append(&cmd, sv_of(&ql));
        str_push(&cmd, ' ');
        str_append(&cmd, sv_of(&qs));
        mail_wipe(&qs);
        str_free(&qs);
        str_free(&ql);
    }
    const bool sasl = ir.len != 0;
    const bool sasl_ir = sasl && has_cap(c, "sasl-ir");
    Str tag = next_tag(c);
    Str line = str_from(sv_of(&tag));
    str_push(&line, ' ');
    str_append(&line, sv_of(&cmd));
    if (sasl_ir) {
        str_push(&line, ' ');
        str_append(&line, sv_of(&ir));
    }
    str_append_cstr(&line, "\r\n");
    *io = conn_write(c, sv_of(&line), d);
    mail_wipe(&line);
    str_free(&line);
    mail_wipe(&cmd);
    str_free(&cmd);
    bool sent_ir = sasl_ir;
    Str status = STR_INIT;
    Str resp = STR_INIT;
    while (*io == IO_OK) {
        *io = conn_read_response(c, d, &resp);
        if (*io != IO_OK) break;
        if (resp.ptr[0] == '+') {
            // The challenge for the initial response, or (after it) the
            // server's error details: answered with an empty line.
            Str reply = STR_INIT;
            if (sasl && !sent_ir) str_set(&reply, sv_of(&ir));
            str_append_cstr(&reply, "\r\n");
            sent_ir = true;
            *io = conn_write(c, sv_of(&reply), d);
            mail_wipe(&reply);
            str_free(&reply);
            continue;
        }
        if (starts_with_tag(sv_of(&resp), &tag)) {
            Str st = status_of(sv_of(&resp), sv_of(&tag));
            str_free(&status);
            status = st;
            break;
        }
    }
    str_free(&resp);
    mail_wipe(&ir);
    str_free(&ir);
    str_free(&tag);
    bool ok = false;
    if (*io != IO_OK) {
        set_err(error, *io == IO_CANCELLED   ? "cancelled"
                       : *io == IO_TIMED_OUT ? "the mail server timed out"
                                             : "the connection broke");
    } else if (starts_with_i(sv_of(&status), "OK")) {
        ok = true;
    } else {
        Str why = mail_describe_curl_failure(67, sv_make("", 0), a);
        str_set(error, sv_of(&why));
        str_free(&why);
        if (sv_find(sv_of(&status), SV_LIT("Application-specific password required"), 0) != NPOS) {
            // Gmail with 2-Step Verification: the account password is never accepted over IMAP.
            str_set(error, SV_LIT("login refused for "));
            str_append(error, login);
            str_append_cstr(error, " -- Google wants an app password, not your account password: make one at "
                                   "https://myaccount.google.com/apppasswords (or sign in with the browser: "
                                   ":MailSetup google)");
        } else if (!mail_account_uses_oauth(a) && status.len) {
            str_append_cstr(error, ": ");
            str_append(error, sv_of(&status));
        }
    }
    str_free(&status);
    return ok;
}

// Takes in what the server said while the connection sat in the pool
// (new-mail counts, a BYE); false when it is gone.
static bool conn_alive(Conn *c) {
    if (c->dead || c->fd < 0) return false;
    const Deadline now = {time_monotonic_ns() + 200 * NS_PER_MS, NULL};
    Str resp = STR_INIT;
    bool alive = true;
    for (;;) {
        struct pollfd p = {c->fd, POLLIN, 0};
        const bool pending = (c->ssl && SSL_pending(c->ssl) > 0) || poll(&p, 1, 0) > 0;
        if (!pending) break;
        if (conn_fill(c, &now, true) != IO_OK) {
            alive = false;
            break;
        }
        while (take_response(c, &resp)) {
            if (starts_with_i(sv_of(&resp), "* BYE")) c->dead = true;
            track(c, sv_of(&resp));
        }
        if (c->dead) {
            alive = false;
            break;
        }
    }
    str_free(&resp);
    return alive;
}

// Best effort, without waiting for the reply.
static void conn_logout(Conn *c) {
    if (c->dead || c->fd < 0) return;
    Str tag = next_tag(c);
    str_append_cstr(&tag, " LOGOUT\r\n");
    const Deadline d = {time_monotonic_ns() + 200 * NS_PER_MS, NULL};
    conn_write(c, sv_of(&tag), &d);
    str_free(&tag);
}

// --- The pool ---------------------------------------------------------------

typedef struct ConnVec {
    Conn **items;
    size_t len, cap;
} ConnVec;

static Mutex g_pool_mutex;
static StrMap g_pool;  // pool key -> ConnVec; never freed (workers may hand connections back at exit)
static Once g_pool_once = ONCE_INIT;

static void pool_init(void) {
    mutex_init(&g_pool_mutex);
    strmap_init(&g_pool, sizeof(ConnVec));
}

static void pool_lock(void) {
    once_run(&g_pool_once, pool_init);
    mutex_lock(&g_pool_mutex);
}

static Str pool_key(const MailAccount *a) {
    Str k = mail_lower(mail_account_login(a));
    Str host = mail_lower(sv_of(&a->imap_host));
    str_push(&k, '|');
    str_append(&k, sv_of(&host));
    str_appendf(&k, ":%d", a->imap_port);
    if (a->insecure) str_append_cstr(&k, "|plain");
    str_free(&host);
    return k;
}

// An idle pooled connection for `key`, preferring one that has `mailbox`
// selected already; NULL when there is none worth reusing.
static Conn *pool_acquire(StrView key, StrView mailbox) {
    ConnVec stale = {NULL, 0, 0};
    Conn *got = NULL;
    pool_lock();
    ConnVec *idle = strmap_get(&g_pool, key);
    if (idle) {
        const int64_t now = time_monotonic_ns();
        for (size_t i = 0; i < idle->len;) {
            if (now - idle->items[i]->last_used > IDLE_MAX_NS) {
                array_push(&stale, idle->items[i]);
                array_remove(idle, i);
            } else {
                i++;
            }
        }
        size_t pick = idle->len;
        for (size_t i = 0; i < idle->len; i++) {
            if (sv_eq(sv_of(&idle->items[i]->selected), mailbox)) pick = i;
        }
        if (pick == idle->len && idle->len) pick = idle->len - 1;  // the most recently used
        if (pick < idle->len) {
            got = idle->items[pick];
            array_remove(idle, pick);
        }
    }
    mutex_unlock(&g_pool_mutex);
    for (size_t i = 0; i < stale.len; i++) {
        conn_logout(stale.items[i]);
        conn_free(stale.items[i]);
    }
    array_free(&stale);
    return got;
}

static void pool_release(StrView key, Conn *c) {
    if (!c) return;
    if (c->dead) {
        conn_free(c);
        return;
    }
    c->last_used = time_monotonic_ns();
    Conn *evicted = NULL;
    pool_lock();
    ConnVec *idle = strmap_put(&g_pool, key, NULL);
    array_push(idle, c);
    if (idle->len > POOL_MAX) {
        evicted = idle->items[0];
        array_remove(idle, 0);
    }
    mutex_unlock(&g_pool_mutex);
    if (evicted) {
        conn_logout(evicted);
        conn_free(evicted);
    }
}

// ";UID=42" -> 42; 0 for anything else.
static uint32_t uid_of_suffix(StrView suffix) {
    if (!starts_with_i(suffix, ";UID=")) return 0;
    Str s = str_from(suffix);
    const uint32_t v = (uint32_t)strtoul(str_cstr(&s) + 5, NULL, 10);
    str_free(&s);
    return v;
}

typedef enum Outcome { OUTCOME_DONE, OUTCOME_BROKEN, OUTCOME_UNAVAILABLE } Outcome;

static Outcome fail_io(Io io, bool answered, MailImapResult *r) {
    if (io == IO_FAILED && !answered) return OUTCOME_BROKEN;
    set_err(&r->error, io == IO_CANCELLED   ? "cancelled"
                       : io == IO_TIMED_OUT ? "the mail server timed out"
                                            : "the connection broke");
    return OUTCOME_DONE;
}

static void push_sent(MailImapResult *r, const Str *tag, StrView cmd) {
    Str line = str_from(sv_of(tag));
    str_push(&line, ' ');
    str_append(&line, cmd);
    strlist_push(&r->trace.sent, sv_of(&line));
    str_free(&line);
}

// The steps over `c`. Broken: the connection failed before the first
// command was answered (a reused one the server had dropped) -- safe to
// run them again on a fresh one.
static Outcome run_steps(Conn *c, const MailLogin *s, const MailImapStep *steps, size_t n, bool traced,
                         const Deadline *d, MailImapResult *r) {
    Str received = STR_INIT, tag = STR_INIT, status = STR_INIT, out = STR_INIT, cmd = STR_INIT;
    bool answered = false;
    bool touched_mailbox = false;
    Outcome result = OUTCOME_DONE;
    bool finished = false;  // returned early: skip the closing counts
    for (size_t i = 0; i < n && !finished; i++) {
        const MailImapStep *st = &steps[i];
        if (st->mailbox.len && !sv_eq(st->mailbox, sv_of(&c->selected))) {
            touched_mailbox = true;
            str_clear(&c->selected);
            Str sel_received = STR_INIT;
            Str q = mail_imap_quote(st->mailbox);
            Str select = str_from(SV_LIT("SELECT "));
            str_append(&select, sv_of(&q));
            const Io io = conn_command(c, sv_of(&select), d, &tag, &sel_received, &status);
            if (io != IO_OK) {
                result = fail_io(io, answered, r);
                finished = true;
            } else {
                answered = true;
                push_sent(r, &tag, sv_of(&select));
                str_append(&received, sv_of(&sel_received));
                if (!starts_with_i(sv_of(&status), "OK")) {
                    Str why = mail_describe_curl_failure(78, sv_make("", 0), &s->account);
                    str_set(&r->error, sv_of(&why));
                    str_append_cstr(&r->error, ": ");
                    str_append(&r->error, sv_of(&status));
                    str_free(&why);
                    str_set(&r->trace.received, sv_of(&received));
                    if (traced) mail_parse_imap_stream(sv_of(&received), &r->responses);
                    finished = true;
                } else {
                    str_set(&c->selected, st->mailbox);
                    MailImapResponseList rs = {NULL, 0, 0};
                    mail_parse_imap_stream(sv_of(&sel_received), &rs);
                    c->sel = mail_read_select(&rs);
                    mail_imap_response_list_free(&rs);
                }
            }
            str_free(&select);
            str_free(&q);
            str_free(&sel_received);
            if (finished) break;
        } else if (st->mailbox.len) {
            touched_mailbox = true;
        }
        str_set(&cmd, st->request);
        uint32_t fetch_uid = 0;
        if (cmd.len == 0) {
            fetch_uid = uid_of_suffix(st->url_suffix);
            if (fetch_uid == 0) {
                result = OUTCOME_UNAVAILABLE;  // a URL form only curl knows
                finished = true;
                break;
            }
            str_free(&cmd);
            cmd = str_printf("UID FETCH %u BODY[]", (unsigned)fetch_uid);
        }
        str_clear(&out);
        const Io io = conn_command(c, sv_of(&cmd), d, &tag, &out, &status);
        if (io != IO_OK) {
            result = fail_io(io, answered, r);
            finished = true;
            break;
        }
        answered = true;
        push_sent(r, &tag, sv_of(&cmd));
        str_append(&received, sv_of(&out));
        if (!starts_with_i(sv_of(&status), "OK")) {
            Str why = mail_describe_curl_failure(fetch_uid ? 78 : 21, sv_make("", 0), &s->account);
            str_set(&r->error, sv_of(&why));
            str_free(&why);
            if (!fetch_uid) {
                str_append_cstr(&r->error, ": ");
                str_append(&r->error, sv_of(&status));
            }
            break;
        }
        if (fetch_uid) {
            MailImapResponseList rs = {NULL, 0, 0};
            MailUidBodyList bodies = {NULL, 0, 0};
            mail_parse_imap_stream(sv_of(&out), &rs);
            mail_read_fetch_bodies(&rs, &bodies);
            for (size_t k = 0; k < bodies.len; k++) {
                if (bodies.items[k].uid == fetch_uid) str_append(&r->body, sv_of(&bodies.items[k].raw));
            }
            mail_uid_body_list_free(&bodies);
            mail_imap_response_list_free(&rs);
            if (r->body.len == 0) {
                Str why = mail_describe_curl_failure(78, sv_make("", 0), &s->account);
                str_set(&r->error, sv_of(&why));
                str_free(&why);
                break;
            }
        }
    }
    if (!finished) {
        // A reused selection sent no SELECT this time: its counts, as curl's
        // SELECT would have reported them, close the stream (mail_read_select
        // keeps the last EXISTS it sees).
        if (touched_mailbox && c->selected.len) {
            str_appendf(&received, "* %u EXISTS\r\n", (unsigned)c->sel.exists);
            if (c->sel.uidvalidity) str_appendf(&received, "* OK [UIDVALIDITY %u]\r\n", (unsigned)c->sel.uidvalidity);
            if (c->sel.uidnext) str_appendf(&received, "* OK [UIDNEXT %u]\r\n", (unsigned)c->sel.uidnext);
        }
        str_set(&r->trace.received, sv_of(&received));
        if (traced) mail_parse_imap_stream(sv_of(&r->trace.received), &r->responses);
        r->ok = r->error.len == 0;
    }
    str_free(&received);
    str_free(&tag);
    str_free(&status);
    str_free(&out);
    str_free(&cmd);
    return result;
}

static bool g_native_off = false;
static Once g_native_once = ONCE_INIT;

static void native_init(void) {
    const char *v = getenv("MEP_MAIL_CURL");
    g_native_off = v && *v && strcmp(v, "0") != 0;
}

bool mail_native_imap_available(void) {
    once_run(&g_native_once, native_init);
    return !g_native_off;
}

static void reset_result(MailImapResult *r) {
    mail_imap_result_free(r);
    memset(r, 0, sizeof(*r));
}

// Each step's command verb only, for the log (never a search term or a secret).
static void step_verbs(Str *what, const MailImapStep *steps, size_t n) {
    for (size_t i = 0; i < n; i++) {
        const StrView req = steps[i].request;
        Str verb = STR_INIT;
        if (req.len == 0) {
            str_set(&verb, SV_LIT("FETCH-URL"));
        } else {
            const size_t sp = sv_find_char(req, ' ', 0);
            str_set(&verb, sp == NPOS ? req : sv_make(req.ptr, sp));
        }
        if ((sv_eq_cstr(sv_of(&verb), "UID") || sv_eq_cstr(sv_of(&verb), "uid")) && req.len > 4) {
            const size_t sp = sv_find_char(req, ' ', 4);
            str_set(&verb, SV_LIT("UID "));
            str_append(&verb, sp == NPOS ? sv_tail(req, 4) : sv_make(req.ptr + 4, sp - 4));
        }
        if (what->len) str_append_cstr(what, " + ");
        str_append(what, sv_of(&verb));
        str_free(&verb);
    }
}

bool mail_run_imap_native(const MailLogin *s, const MailImapStep *steps, size_t n, bool traced,
                          const MailCancel *cancel, int timeout_ms, MailImapResult *r) {
    if (!mail_native_imap_available() || n == 0) return false;
    const Deadline d = {time_monotonic_ns() + (int64_t)timeout_ms * NS_PER_MS, cancel};
    Str key = pool_key(&s->account);
    const StrView first_mailbox = steps[0].mailbox;
    const int64_t started = time_monotonic_ns();
    Str how = STR_INIT;
    bool handled = true;
    for (int attempt = 0; attempt < 2; attempt++) {
        Conn *c = attempt == 0 ? pool_acquire(sv_of(&key), first_mailbox) : NULL;
        if (c && !conn_alive(c)) {
            conn_free(c);
            c = NULL;
        }
        const bool reused = c != NULL;
        if (!c) {
            c = conn_new();
            Str error = STR_INIT;
            bool tls_failed = false;
            const int64_t t0 = time_monotonic_ns();
            if (!conn_open(c, &s->account, &d, &error, &tls_failed)) {
                if (tls_failed) {
                    Str line = str_from(SV_LIT("imap: own connection failed ("));
                    str_append(&line, sv_of(&error));
                    str_append_cstr(&line, "), using curl");
                    mail_log(sv_of(&line));
                    str_free(&line);
                    handled = false;
                } else {
                    reset_result(r);
                    str_set(&r->error, sv_of(&error));
                }
                str_free(&error);
                conn_free(c);
                str_free(&how);
                str_free(&key);
                return handled;
            }
            Io io = IO_OK;
            if (!conn_login(c, s, &d, &error, &io)) {
                reset_result(r);
                str_set(&r->error, sv_of(&error));
                str_free(&error);
                conn_free(c);
                str_free(&how);
                str_free(&key);
                return true;
            }
            str_free(&error);
            str_clear(&how);
            str_appendf(&how, "new connection (login %lld ms)", (long long)((time_monotonic_ns() - t0) / NS_PER_MS));
        } else {
            str_set(&how, sv_eq(sv_of(&c->selected), first_mailbox) && first_mailbox.len
                              ? SV_LIT("reused connection, already selected")
                              : SV_LIT("reused connection"));
        }
        reset_result(r);
        const Outcome o = run_steps(c, s, steps, n, traced, &d, r);
        if (o == OUTCOME_UNAVAILABLE) {
            pool_release(sv_of(&key), c);
            str_free(&how);
            str_free(&key);
            return false;
        }
        if (o == OUTCOME_BROKEN && reused) {
            conn_free(c);  // the server had dropped it: once more on a fresh one
            continue;
        }
        if (o == OUTCOME_BROKEN) set_err(&r->error, "the connection broke");
        pool_release(sv_of(&key), c);
        break;
    }
    Str what = STR_INIT;
    step_verbs(&what, steps, n);
    const long long ms = (long long)((time_monotonic_ns() - started) / NS_PER_MS);
    const size_t bytes = traced ? r->trace.received.len : r->body.len;
    const bool throttled = sv_find(sv_of(&r->trace.received), SV_LIT("[THROTTLED]"), 0) != NPOS;
    Str line = str_from(SV_LIT("imap "));
    str_append(&line, sv_of(&what));
    str_appendf(&line, ": %lld ms, %zu KB, ", ms, bytes / 1024);
    str_append(&line, sv_of(&how));
    if (throttled) str_append_cstr(&line, ", server throttling");
    if (r->error.len) {
        str_append_cstr(&line, ", failed: ");
        str_append(&line, sv_of(&r->error));
    }
    mail_log(sv_of(&line));
    str_free(&line);
    str_free(&what);
    str_free(&how);
    str_free(&key);
    return true;
}

void mail_close_imap_connections(void) {
    pool_lock();
    StrMap all = g_pool;
    strmap_init(&g_pool, sizeof(ConnVec));
    mutex_unlock(&g_pool_mutex);
    for (size_t i = 0; i < strmap_len(&all); i++) {
        ConnVec *v = strmap_value_at(&all, i);
        for (size_t k = 0; k < v->len; k++) {
            conn_logout(v->items[k]);
            conn_free(v->items[k]);
        }
        array_free(v);
    }
    strmap_free(&all);
}

#endif
