// The email client's network half (mail_net.h).

// Must precede every system header: posix_spawn, socketpair, MSG_NOSIGNAL
// and friends under -std=c17.
#if !defined(_WIN32) && !defined(__EMSCRIPTEN__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE
#endif

#if defined(_WIN32)
// Before platform_compat.h: it pulls in <windows.h>, which must come after
// the Winsock headers.
#include <winsock2.h>
#include <ws2tcpip.h>
#endif

#include "mail_net.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "base/array.h"
#include "base/fs.h"
#include "base/map.h"
#include "base/mem.h"
#include "base/sort.h"
#include "base/thread.h"
#include "json.h"
#include "mail_crypto.h"
#include "mail_imap.h"
#include "persist.h"
#include "platform_compat.h"
#if defined(__APPLE__)
#include "mail_keychain_macos.h"
#endif

#if defined(_WIN32)
#include <direct.h>
#include <sys/utime.h>
#include <wincrypt.h>
#include <windows.h>
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <utime.h>
extern char **environ;
#endif

#define NPOS SV_NPOS

static StrView sv_of(const Str *s) { return sv_make(s->ptr ? s->ptr : "", s->len); }
static StrView svc(const char *c) { return sv_from_cstr(c); }

static void str_set_cstr(Str *s, const char *c) { str_set(s, svc(c)); }

static void str_move(Str *dst, Str *src) {
    str_free(dst);
    *dst = *src;
    str_init(src);
}

/** @brief *error = parts..., when `error` is not NULL. */
static void set_error(Str *error, const char *msg) {
    if (error) str_set_cstr(error, msg);
}

static bool starts_with_c(StrView s, const char *prefix) { return sv_starts_with(s, svc(prefix)); }

static int64_t now_ms(void) { return time_monotonic_ns() / 1000000; }

bool mail_cancel_requested(const MailCancel *c) { return c && c->cancelled && c->cancelled(c->ctx); }

// One lock set for the whole file, made once.
static Mutex g_counts_mutex, g_snapshot_mutex, g_message_cache_mutex, g_log_mutex, g_vault_mutex, g_token_mutex;
#if defined(__APPLE__)
static Mutex g_keychain_mutex;
#endif
static Once g_mutex_once = ONCE_INIT;

static void mutexes_init(void) {
    mutex_init(&g_counts_mutex);
    mutex_init(&g_snapshot_mutex);
    mutex_init(&g_message_cache_mutex);
    mutex_init(&g_log_mutex);
    mutex_init(&g_vault_mutex);
    mutex_init(&g_token_mutex);
#if defined(__APPLE__)
    mutex_init(&g_keychain_mutex);
#endif
}

static void lock(Mutex *m) {
    once_run(&g_mutex_once, mutexes_init);
    mutex_lock(m);
}

// --- Processes ----------------------------------------------------------

void mail_proc_result_init(MailProcResult *r) {
    memset(r, 0, sizeof(*r));
    r->exit_code = -1;
}

void mail_proc_result_free(MailProcResult *r) {
    str_free(&r->out);
    str_free(&r->err);
    mail_proc_result_init(r);
}

#if defined(__EMSCRIPTEN__)

// No processes in a browser sandbox: every request reports spawned == false.
void mail_run_process(const StrView *argv, size_t argc, StrView stdin_data, int timeout_ms, const MailCancel *cancel,
                      MailProcResult *r) {
    (void)argv;
    (void)argc;
    (void)stdin_data;
    (void)timeout_ms;
    (void)cancel;
    (void)r;
}

#elif defined(_WIN32)

static wchar_t *widen_n(const char *s, size_t n) {
    const int len = n ? MultiByteToWideChar(CP_UTF8, 0, s, (int)n, NULL, 0) : 0;
    wchar_t *w = xmalloc(((size_t)len + 1) * sizeof(wchar_t));
    if (len) MultiByteToWideChar(CP_UTF8, 0, s, (int)n, w, len);
    w[len] = L'\0';
    return w;
}

typedef struct WBuf {
    wchar_t *items;
    size_t len, cap;
} WBuf;

static void wbuf_push(WBuf *b, wchar_t c) { array_push(b, c); }

// One argument quoted the way CommandLineToArgvW / the MSVC runtime split them.
static void quote_arg(WBuf *out, StrView arg) {
    wchar_t *a = widen_n(arg.ptr, arg.len);
    const size_t n = wcslen(a);
    if (n && wcspbrk(a, L" \t\n\v\"") == NULL) {
        for (size_t i = 0; i < n; i++) wbuf_push(out, a[i]);
        free(a);
        return;
    }
    wbuf_push(out, L'"');
    size_t backslashes = 0;
    for (size_t i = 0; i < n; i++) {
        const wchar_t c = a[i];
        if (c == L'\\') {
            backslashes++;
            continue;
        }
        const size_t times = c == L'"' ? backslashes * 2 + 1 : backslashes;
        for (size_t k = 0; k < times; k++) wbuf_push(out, L'\\');
        backslashes = 0;
        wbuf_push(out, c);
    }
    for (size_t k = 0; k < backslashes * 2; k++) wbuf_push(out, L'\\');
    wbuf_push(out, L'"');
    free(a);
}

static wchar_t *command_line(const StrView *argv, size_t argc) {
    WBuf cmd = {NULL, 0, 0};
    for (size_t i = 0; i < argc; i++) {
        if (cmd.len) wbuf_push(&cmd, L' ');
        quote_arg(&cmd, argv[i]);
    }
    wbuf_push(&cmd, L'\0');
    return cmd.items;
}

typedef struct ReadJob {
    HANDLE h;
    Str *dst;
} ReadJob;

static void read_all(void *ctx) {
    ReadJob *j = ctx;
    char buf[8192];
    DWORD n = 0;
    while (ReadFile(j->h, buf, sizeof(buf), &n, NULL) && n > 0) str_append_n(j->dst, buf, n);
}

void mail_run_process(const StrView *argv, size_t argc, StrView stdin_data, int timeout_ms, const MailCancel *cancel,
                      MailProcResult *r) {
    if (argc == 0) return;
    SECURITY_ATTRIBUTES sa;
    memset(&sa, 0, sizeof(sa));
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;
    HANDLE in_r = NULL, in_w = NULL, out_r = NULL, out_w = NULL, err_r = NULL, err_w = NULL;
    if (!CreatePipe(&in_r, &in_w, &sa, 0) || !CreatePipe(&out_r, &out_w, &sa, 0) || !CreatePipe(&err_r, &err_w, &sa, 0)) {
        return;
    }
    SetHandleInformation(in_w, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(out_r, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(err_r, HANDLE_FLAG_INHERIT, 0);
    wchar_t *cmd = command_line(argv, argc);
    STARTUPINFOW si;
    memset(&si, 0, sizeof(si));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = in_r;
    si.hStdOutput = out_w;
    si.hStdError = err_w;
    PROCESS_INFORMATION pi;
    memset(&pi, 0, sizeof(pi));
    const BOOL ok = CreateProcessW(NULL, cmd, NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi);
    free(cmd);
    CloseHandle(in_r);
    CloseHandle(out_w);
    CloseHandle(err_w);
    if (!ok) {
        CloseHandle(in_w);
        CloseHandle(out_r);
        CloseHandle(err_r);
        return;
    }
    r->spawned = true;
    ReadJob out_job = {out_r, &r->out}, err_job = {err_r, &r->err};
    Thread out_thread, err_thread;
    memset(&out_thread, 0, sizeof(out_thread));
    memset(&err_thread, 0, sizeof(err_thread));
    thread_start(&out_thread, read_all, &out_job);
    thread_start(&err_thread, read_all, &err_job);
    DWORD written = 0;
    size_t off = 0;
    while (off < stdin_data.len &&
           WriteFile(in_w, stdin_data.ptr + off, (DWORD)(stdin_data.len - off), &written, NULL) && written > 0) {
        off += written;
    }
    CloseHandle(in_w);
    const int64_t start = now_ms();
    for (;;) {
        if (WaitForSingleObject(pi.hProcess, 100) == WAIT_OBJECT_0) break;
        const int64_t ms = now_ms() - start;
        if (mail_cancel_requested(cancel)) r->cancelled = true;
        if (ms > timeout_ms) r->timed_out = true;
        if (r->cancelled || r->timed_out) {
            TerminateProcess(pi.hProcess, 1);
            WaitForSingleObject(pi.hProcess, 2000);
            break;
        }
    }
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    r->exit_code = (int)code;
    thread_join(&out_thread);
    thread_join(&err_thread);
    CloseHandle(out_r);
    CloseHandle(err_r);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
}

#else

static char **c_argv(const StrView *argv, size_t argc) {
    char **args = xcalloc(argc + 1, sizeof(char *));
    for (size_t i = 0; i < argc; i++) args[i] = xstrndup(argv[i].ptr, argv[i].len);
    return args;
}

static void free_argv(char **args) {
    for (size_t i = 0; args[i]; i++) free(args[i]);
    free(args);
}

void mail_run_process(const StrView *argv, size_t argc, StrView stdin_data, int timeout_ms, const MailCancel *cancel,
                      MailProcResult *r) {
    if (argc == 0) return;
    // stdin is a socket rather than a pipe so a child that dies before
    // reading it costs an EPIPE, not a SIGPIPE through the whole editor.
    int in_sv[2] = {-1, -1}, out_p[2] = {-1, -1}, err_p[2] = {-1, -1};
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, in_sv) != 0) return;
    if (pipe(out_p) != 0 || pipe(err_p) != 0) {
        const int fds[6] = {in_sv[0], in_sv[1], out_p[0], out_p[1], err_p[0], err_p[1]};
        for (int i = 0; i < 6; i++) {
            if (fds[i] >= 0) close(fds[i]);
        }
        return;
    }
#if defined(__APPLE__)
    int one = 1;
    setsockopt(in_sv[0], SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_adddup2(&fa, in_sv[1], 0);
    posix_spawn_file_actions_adddup2(&fa, out_p[1], 1);
    posix_spawn_file_actions_adddup2(&fa, err_p[1], 2);
    {
        const int fds[6] = {in_sv[0], in_sv[1], out_p[0], out_p[1], err_p[0], err_p[1]};
        for (int i = 0; i < 6; i++) posix_spawn_file_actions_addclose(&fa, fds[i]);
    }
    posix_spawnattr_t attr;
    posix_spawnattr_init(&attr);
    short flags = 0;
#if defined(__APPLE__)
    flags |= POSIX_SPAWN_CLOEXEC_DEFAULT;  // nothing else of mep's leaks into the child
#endif
    // The child starts with default signal dispositions.
    sigset_t def;
    sigemptyset(&def);
    sigaddset(&def, SIGPIPE);
    posix_spawnattr_setsigdefault(&attr, &def);
    flags |= POSIX_SPAWN_SETSIGDEF;
    posix_spawnattr_setflags(&attr, flags);
    char **args = c_argv(argv, argc);
    pid_t pid = -1;
    const int rc = posix_spawnp(&pid, args[0], &fa, &attr, args, environ);
    free_argv(args);
    posix_spawn_file_actions_destroy(&fa);
    posix_spawnattr_destroy(&attr);
    close(in_sv[1]);
    close(out_p[1]);
    close(err_p[1]);
    if (rc != 0) {
        close(in_sv[0]);
        close(out_p[0]);
        close(err_p[0]);
        return;
    }
    r->spawned = true;
    int in_fd = in_sv[0];
    fcntl(in_fd, F_SETFL, fcntl(in_fd, F_GETFL) | O_NONBLOCK);
    size_t in_off = 0;
    if (stdin_data.len == 0) {
        close(in_fd);
        in_fd = -1;
    }
    int out_fd = out_p[0], err_fd = err_p[0];
    const int64_t start = now_ms();
    bool killed = false;
    while (out_fd >= 0 || err_fd >= 0) {
        struct pollfd pfd[3];
        nfds_t n = 0;
        int idx_in = -1, idx_out = -1, idx_err = -1;
        if (in_fd >= 0) {
            idx_in = (int)n;
            pfd[n].fd = in_fd;
            pfd[n].events = POLLOUT;
            pfd[n++].revents = 0;
        }
        if (out_fd >= 0) {
            idx_out = (int)n;
            pfd[n].fd = out_fd;
            pfd[n].events = POLLIN;
            pfd[n++].revents = 0;
        }
        if (err_fd >= 0) {
            idx_err = (int)n;
            pfd[n].fd = err_fd;
            pfd[n].events = POLLIN;
            pfd[n++].revents = 0;
        }
        const int pr = poll(pfd, n, 100);
        const int64_t ms = now_ms() - start;
        if (!killed && (mail_cancel_requested(cancel) || ms > timeout_ms)) {
            if (mail_cancel_requested(cancel)) r->cancelled = true;
            else r->timed_out = true;
            kill(pid, SIGKILL);
            killed = true;
        }
        if (pr <= 0) continue;
        if (idx_in >= 0 && (pfd[idx_in].revents & (POLLOUT | POLLERR | POLLHUP))) {
#if defined(__APPLE__)
            const ssize_t w = write(in_fd, stdin_data.ptr + in_off, stdin_data.len - in_off);
#else
            const ssize_t w = send(in_fd, stdin_data.ptr + in_off, stdin_data.len - in_off, MSG_NOSIGNAL);
#endif
            if (w > 0) in_off += (size_t)w;
            if (w < 0 || in_off >= stdin_data.len) {
                shutdown(in_fd, SHUT_WR);
                close(in_fd);
                in_fd = -1;
            }
        }
        char buf[16384];
        for (int which = 0; which < 2; which++) {
            const int idx = which == 0 ? idx_out : idx_err;
            int *fd = which == 0 ? &out_fd : &err_fd;
            if (idx < 0 || *fd < 0 || !(pfd[idx].revents & (POLLIN | POLLHUP | POLLERR))) continue;
            const ssize_t got = read(*fd, buf, sizeof(buf));
            if (got > 0) {
                str_append_n(which == 0 ? &r->out : &r->err, buf, (size_t)got);
            } else {
                close(*fd);
                *fd = -1;
            }
        }
    }
    if (in_fd >= 0) close(in_fd);
    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
    }
    if (WIFEXITED(status)) r->exit_code = WEXITSTATUS(status);
    else r->exit_code = -1;
}

#endif

/** @brief mail_run_process over C-string arguments (NULL-terminated list). */
static void run_argv(const char *const *argv, StrView stdin_data, int timeout_ms, const MailCancel *cancel,
                     MailProcResult *r) {
    StrView views[16];
    size_t n = 0;
    while (argv[n] && n < 16) {
        views[n] = svc(argv[n]);
        n++;
    }
    mail_run_process(views, n, stdin_data, timeout_ms, cancel, r);
}

// --- Paths --------------------------------------------------------------

static void make_dir(const char *path) {
#if defined(_WIN32)
    _mkdir(path);
#else
    mkdir(path, 0700);
#endif
}

static const char *null_device(void) {
#if defined(_WIN32)
    return "NUL";
#else
    return "/dev/null";
#endif
}

static const char *curl_program(void) {
#if defined(_WIN32)
    return "curl.exe";
#else
    return "curl";
#endif
}

static void random_name(Str *out) {
    uint32_t v[2] = {0, 0};
    if (!os_random_bytes(v, sizeof(v))) {
        static AtomicInt counter;
        v[0] = (uint32_t)time_monotonic_ns();
        v[1] = (uint32_t)atomic_int_add(&counter, 1) ^ (uint32_t)time(NULL);
    }
    str_appendf(out, "%08x%08x", (unsigned)v[0], (unsigned)v[1]);
}

/** @brief `dir` + `tail` as a fresh Str. */
static Str path_plus(const Str *dir, const char *tail) {
    Str p = str_from(sv_of(dir));
    str_append_cstr(&p, tail);
    return p;
}

static void make_dir_under(const Str *dir, const char *tail) {
    Str p = path_plus(dir, tail);
    make_dir(str_cstr(&p));
    str_free(&p);
}

static void chmod_private(const char *path) {
#if !defined(_WIN32)
    chmod(path, 0600);
#else
    (void)path;
#endif
}

Str mail_data_dir(void) {
    Str base = persist_data_dir();
#if defined(_WIN32)
    if (base.len == 0) {
        const char *appdata = getenv("APPDATA");
        if (appdata && *appdata) {
            str_set_cstr(&base, appdata);
            str_append_cstr(&base, "\\mep");
            make_dir(str_cstr(&base));
        }
    }
#endif
    if (base.len == 0) return base;
    Str dir = path_plus(&base, "/mail");
    str_free(&base);
    make_dir(str_cstr(&dir));
#if !defined(_WIN32)
    // Owner-only, even if something created it looser: drafts, the vault
    // and (on systems without a keyring) secrets live under it.
    chmod(str_cstr(&dir), 0700);
#endif
    return dir;
}

/** @brief mail_data_dir() + `tail`, or "" without a data directory. */
static Str data_path(const char *tail) {
    Str dir = mail_data_dir();
    if (dir.len == 0) return dir;
    str_append_cstr(&dir, tail);
    return dir;
}

Str mail_accounts_path(void) { return data_path("/accounts.json"); }

bool mail_curl_available(void) { return platform_program_on_path(curl_program()); }

// A private temp file holding `data`; "" (with *error) on failure. Removed by the caller.
static Str write_temp_file(StrView data, Str *error) {
    Str dir = mail_data_dir();
    if (dir.len == 0) {
        set_error(error, "no data directory for mail");
        return dir;
    }
    make_dir_under(&dir, "/tmp");
    Str path = path_plus(&dir, "/tmp/");
    str_free(&dir);
    random_name(&path);
    str_append_cstr(&path, ".eml");
    if (!fs_write_file(str_cstr(&path), data)) {
        if (error) {
            str_set_cstr(error, "cannot write ");
            str_append(error, sv_of(&path));
        }
        str_free(&path);
        return path;
    }
    chmod_private(str_cstr(&path));
    return path;
}

/** @brief Whether `path` opens for reading (what `std::ifstream in(path); if (in)` asked). */
static bool readable(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    fclose(f);
    return true;
}

// --- Secrets ------------------------------------------------------------

#if !defined(_WIN32)  // the Keychain and secret-tool service name (Windows keeps DPAPI files)
static const char kService[] = "mep-mail";
#endif

static Str secret_file_path(const MailAccount *a) {
    Str dir = mail_data_dir();
    if (dir.len == 0) return dir;
    make_dir_under(&dir, "/secrets");
    Str name = mail_safe_filename(a->id.len == 0 ? sv_of(&a->email) : sv_of(&a->id));
    Str path = path_plus(&dir, "/secrets/");
    str_append(&path, sv_of(&name));
    str_append_cstr(&path, ".secret");
    str_free(&name);
    str_free(&dir);
    return path;
}

static StrView first_line(StrView s) {
    const size_t nl = sv_find_any(s, "\r\n", 0);
    return nl == NPOS ? s : sv_make(s.ptr, nl);
}

#if defined(_WIN32)
static Str dpapi_protect(StrView plain, bool protect) {
    DATA_BLOB in = {(DWORD)plain.len, (BYTE *)plain.ptr};
    DATA_BLOB out;
    memset(&out, 0, sizeof(out));
    const BOOL ok = protect ? CryptProtectData(&in, L"mep mail", NULL, NULL, NULL, CRYPTPROTECT_UI_FORBIDDEN, &out)
                            : CryptUnprotectData(&in, NULL, NULL, NULL, NULL, CRYPTPROTECT_UI_FORBIDDEN, &out);
    if (!ok) return str_from_cstr("");
    Str result = str_from(sv_make((const char *)out.pbData, out.cbData));
    LocalFree(out.pbData);
    return result;
}
#endif

static Str read_secret_file(const MailAccount *a, bool encrypted) {
    Str path = secret_file_path(a);
    Str data = STR_INIT;
    const bool ok = path.len && fs_read_file(str_cstr(&path), &data);
    str_free(&path);
    if (!ok) {
        str_free(&data);
        return data;
    }
#if defined(_WIN32)
    if (encrypted) {
        Str plain = dpapi_protect(sv_of(&data), false);
        mail_wipe(&data);
        str_free(&data);
        return plain;
    }
#else
    (void)encrypted;
#endif
    Str line = str_from(first_line(sv_of(&data)));
    mail_wipe(&data);
    str_free(&data);
    return line;
}

static bool write_secret_file(const MailAccount *a, StrView secret, bool encrypted, Str *error) {
    Str path = secret_file_path(a);
    if (path.len == 0) {
        set_error(error, "no data directory for mail");
        return false;
    }
    Str data = str_from(secret);
#if defined(_WIN32)
    if (encrypted) {
        mail_wipe(&data);
        str_free(&data);
        data = dpapi_protect(secret, true);
        if (data.len == 0) {
            set_error(error, "Windows could not encrypt the password (DPAPI)");
            str_free(&path);
            return false;
        }
    }
#else
    (void)encrypted;
#endif
    remove(str_cstr(&path));
    bool ok;
#if !defined(_WIN32)
    const int fd = open(str_cstr(&path), O_WRONLY | O_CREAT | O_TRUNC, 0600);
    ok = fd >= 0;
    if (ok) {
        const ssize_t w = write(fd, data.ptr ? data.ptr : "", data.len);
        close(fd);
        ok = w == (ssize_t)data.len;
    }
#else
    ok = fs_write_file(str_cstr(&path), sv_of(&data));
#endif
    if (!ok && error) {
        str_set_cstr(error, "cannot write ");
        str_append(error, sv_of(&path));
    }
    mail_wipe(&data);
    str_free(&data);
    str_free(&path);
    return ok;
}

/** @brief The shell command line for a secret_command (argv in `buf`, NULL-terminated). */
static void shell_argv(const char *command, const char *buf[4]) {
#if defined(_WIN32)
    buf[0] = "cmd.exe";
    buf[1] = "/c";
#else
    buf[0] = "/bin/sh";
    buf[1] = "-c";
#endif
    buf[2] = command;
    buf[3] = NULL;
}

// --- OAuth clients and the mail log ------------------------------------------

/** @brief Writes `data` to `path`.tmp (owner-only), then renames it over `path`. */
static bool write_private_file(const char *path, StrView data) {
    Str tmp = str_from_cstr(path);
    str_append_cstr(&tmp, ".tmp");
    bool ok = fs_write_file(str_cstr(&tmp), data);
    if (ok) {
        chmod_private(str_cstr(&tmp));
        remove(path);
        ok = rename(str_cstr(&tmp), path) == 0;
    }
    str_free(&tmp);
    return ok;
}

/** @brief Parses the JSON object in file `path` into `*root` (initialised); false (root untouched) otherwise. */
static bool read_json_object(const char *path, JsonValue *root) {
    Str text = STR_INIT;
    const bool read = fs_read_file(path, &text);
    if (!read) str_clear(&text);
    JsonValue v;
    json_init(&v);
    const bool ok = json_parse(sv_of(&text), &v) && v.type == JSON_OBJECT;
    str_free(&text);
    if (ok) {
        json_free(root);
        *root = v;
    } else {
        json_free(&v);
    }
    return ok;
}

static const JsonValue *jget(const JsonValue *obj, const char *key) { return json_object_get(obj, svc(key)); }

static const JsonValue *jget_sv(const JsonValue *obj, StrView key) { return json_object_get(obj, key); }

static StrView jstr(const JsonValue *obj, const char *key, const char *fallback) {
    const JsonValue *v = obj ? jget(obj, key) : NULL;
    return v && v->type == JSON_STRING ? sv_of(&v->string) : svc(fallback);
}

static double jnum(const JsonValue *obj, const char *key, double fallback) {
    const JsonValue *v = obj ? jget(obj, key) : NULL;
    return v && v->type == JSON_NUMBER ? v->number : fallback;
}

static bool jbool(const JsonValue *obj, const char *key, bool fallback) {
    const JsonValue *v = obj ? jget(obj, key) : NULL;
    return v && v->type == JSON_BOOL ? v->boolean : fallback;
}

/** @brief Json::as_int: truncated; out of range (UB in C++) gives INT_MIN, as x86 did. */
static int jint(const JsonValue *obj, const char *key, int fallback) {
    const JsonValue *v = obj ? jget(obj, key) : NULL;
    if (!v || v->type != JSON_NUMBER) return fallback;
    if (!(v->number > -2147483649.0 && v->number < 2147483648.0)) return (-2147483647 - 1);
    return (int)v->number;
}

/** @brief static_cast<uint32_t>(double): defined (wrapping through int64, as x86 did) for every finite input. */
static uint32_t double_to_u32(double d) {
    if (!(d > -9223372036854775808.0 && d < 9223372036854775808.0)) return 0;
    return (uint32_t)(uint64_t)(int64_t)d;
}

static long long double_to_ll(double d) {
    if (!(d > -9223372036854775808.0 && d < 9223372036854775808.0)) return (-9223372036854775807LL - 1);
    return (long long)d;
}

static uint64_t double_to_u64(double d) {
    if (d >= 0 && d < 18446744073709551616.0) return (uint64_t)d;
    if (d < 0 && d > -9223372036854775808.0) return (uint64_t)(int64_t)d;
    return d >= 18446744073709551616.0 ? 0 : 0x8000000000000000ULL;
}

static void config_line(Str *config, const char *key, StrView value) {
    Str q = mail_curl_config_quote(value);
    str_append_cstr(config, key);
    str_append_cstr(config, " = ");
    str_append(config, sv_of(&q));
    str_push(config, '\n');
    str_free(&q);
}

void mail_download_files(const MailQueryList *files, const MailCancel *cancel, MailQueryList *got) {
    if (files->len == 0) return;
    // URLs come from a message: curl may speak only http(s), and the
    // config is built with the same quoting every other secret uses.
    Str config = str_from_cstr("proto = \"=http,https\"\nproto-redir = \"=http,https\"\nlocation\nmax-redirs = 5\n"
                               "max-filesize = 10000000\nconnect-timeout = 10\nmax-time = 30\nfail\n");
    for (size_t i = 0; i < files->len; i++) {
        config_line(&config, "url", sv_of(&files->items[i].key));
        config_line(&config, "output", sv_of(&files->items[i].value));
    }
    const char *argv[] = {curl_program(), "-sS", "--parallel", "--parallel-max", "8", "-K", "-", NULL};
    MailProcResult p;
    mail_proc_result_init(&p);
    run_argv(argv, sv_of(&config), 120000, cancel, &p);
    mail_proc_result_free(&p);
    str_free(&config);
    for (size_t i = 0; i < files->len; i++) {
        uint64_t size = 0;
        if (fs_file_size(str_cstr(&files->items[i].value), &size) && size > 0) {
            MailQueryPair pair = {str_from(sv_of(&files->items[i].key)), str_from(sv_of(&files->items[i].value))};
            array_push(got, pair);
        }
    }
}

static void read_counts(const char *path, JsonValue *root) {
    if (!read_json_object(path, root)) {
        json_free(root);
        json_set_object(root);
    }
}

uint32_t mail_load_mailbox_count(StrView key) {
    Str path = data_path("/counts.json");
    if (path.len == 0) return 0;
    lock(&g_counts_mutex);
    JsonValue root;
    json_init(&root);
    read_counts(str_cstr(&path), &root);
    const JsonValue *v = jget_sv(&root, key);
    const double n = v && v->type == JSON_NUMBER ? v->number : 0.0;
    json_free(&root);
    mutex_unlock(&g_counts_mutex);
    str_free(&path);
    return n > 0 ? double_to_u32(n) : 0;
}

void mail_save_mailbox_count(StrView key, uint32_t count) {
    Str path = data_path("/counts.json");
    if (path.len == 0) return;
    lock(&g_counts_mutex);
    JsonValue root;
    json_init(&root);
    read_counts(str_cstr(&path), &root);
    const JsonValue *old = jget_sv(&root, key);
    if (!(old && old->type == JSON_NUMBER ? old->number == (double)count : -1.0 == (double)count)) {
        json_set_number(json_object_set(&root, key), (double)count);
        Str text = STR_INIT;
        json_dump(&text, &root);
        str_push(&text, '\n');
        write_private_file(str_cstr(&path), sv_of(&text));
        str_free(&text);
    }
    json_free(&root);
    mutex_unlock(&g_counts_mutex);
    str_free(&path);
}

static uint64_t fnv1a(StrView key) {
    uint64_t h = 1469598103934665603ULL;  // FNV-1a: stable across runs
    for (size_t i = 0; i < key.len; i++) h = (h ^ (unsigned char)key.ptr[i]) * 1099511628211ULL;
    return h;
}

// mail_data_dir()/cache/<readable key>-<hash>.json (the hash keeps names that
// mail_safe_filename folds together apart); "" without a data dir.
static Str snapshot_path(const char *kind, StrView key) {
    Str dir = mail_data_dir();
    if (dir.len == 0) return dir;
    make_dir_under(&dir, "/cache");
    Str lower = mail_lower(key);
    Str safe = mail_safe_filename(sv_of(&lower));
    Str path = path_plus(&dir, "/cache/");
    str_appendf(&path, "%s-", kind);
    str_append(&path, sv_of(&safe));
    str_appendf(&path, "-%016llx.json", (unsigned long long)fnv1a(key));
    str_free(&safe);
    str_free(&lower);
    str_free(&dir);
    return path;
}

static bool read_snapshot(const char *path, JsonValue *root) {
    return read_json_object(path, root) && jint(root, "v", 0) == 1;
}

static void strings_json(JsonValue *arr, const StrList *v) {
    json_set_array(arr);
    for (size_t i = 0; i < v->len; i++) json_set_string(json_array_push(arr), sv_of(&v->items[i]));
}

static void json_strings(const JsonValue *a, StrList *v) {
    if (!a || a->type != JSON_ARRAY) return;
    for (size_t i = 0; i < a->len; i++)
        strlist_push(v, a->items[i].type == JSON_STRING ? sv_of(&a->items[i].string) : sv_make("", 0));
}

static void addresses_json(JsonValue *arr, const MailAddressList *addrs) {
    json_set_array(arr);
    for (size_t i = 0; i < addrs->len; i++) {
        JsonValue *pair = json_array_push(arr);
        json_set_array(pair);
        json_set_string(json_array_push(pair), sv_of(&addrs->items[i].name));
        json_set_string(json_array_push(pair), sv_of(&addrs->items[i].email));
    }
}

static StrView json_as_string(const JsonValue *v) {
    return v->type == JSON_STRING ? sv_of(&v->string) : sv_make("", 0);
}

static void json_addresses(const JsonValue *a, MailAddressList *v) {
    if (!a || a->type != JSON_ARRAY) return;
    for (size_t i = 0; i < a->len; i++) {
        const JsonValue *pair = &a->items[i];
        if (pair->type != JSON_ARRAY || pair->len != 2) continue;
        mail_address_list_push(v, json_as_string(&pair->items[0]), json_as_string(&pair->items[1]));
    }
}

bool mail_load_list_snapshot(StrView key, MailSummaryList *msgs, uint32_t *exists) {
    Str path = snapshot_path("list", key);
    if (path.len == 0) return false;
    JsonValue root;
    json_init(&root);
    lock(&g_snapshot_mutex);
    const bool ok = read_snapshot(str_cstr(&path), &root) && sv_eq(jstr(&root, "key", ""), key);
    mutex_unlock(&g_snapshot_mutex);
    str_free(&path);
    if (!ok) {
        json_free(&root);
        return false;
    }
    mail_summary_list_free(msgs);
    const JsonValue *list = jget(&root, "msgs");
    const size_t n = list && list->type == JSON_ARRAY ? list->len : 0;
    for (size_t i = 0; i < n; i++) {
        const JsonValue *j = &list->items[i];
        MailSummary m;
        mail_summary_init(&m);
        m.uid = double_to_u32(jnum(j, "uid", 0));
        m.seq = double_to_u32(jnum(j, "seq", 0));
        json_strings(j->type == JSON_OBJECT ? jget(j, "flags") : NULL, &m.flags);
        m.internal_date = double_to_ll(jnum(j, "idate", -1));
        m.size = double_to_u64(jnum(j, "size", 0));
        str_set(&m.subject, jstr(j, "subject", ""));
        json_addresses(j->type == JSON_OBJECT ? jget(j, "from") : NULL, &m.from);
        json_addresses(j->type == JSON_OBJECT ? jget(j, "to") : NULL, &m.to);
        m.date = double_to_ll(jnum(j, "date", -1));
        str_set(&m.message_id, jstr(j, "mid", ""));
        m.has_attachment = jbool(j, "att", false);
        if (m.uid != 0) array_push(msgs, m);
        else mail_summary_free(&m);
    }
    *exists = double_to_u32(jnum(&root, "exists", 0));
    json_free(&root);
    return true;
}

static void write_snapshot(const Str *path, const JsonValue *root) {
    Str text = STR_INIT;
    json_dump(&text, root);
    str_push(&text, '\n');
    lock(&g_snapshot_mutex);
    write_private_file(str_cstr(path), sv_of(&text));
    mutex_unlock(&g_snapshot_mutex);
    str_free(&text);
}

void mail_save_list_snapshot(StrView key, const MailSummary *msgs, size_t n, uint32_t exists) {
    Str path = snapshot_path("list", key);
    if (path.len == 0) return;
    JsonValue root;
    json_init(&root);
    json_set_object(&root);
    json_set_number(json_object_set(&root, SV_LIT("v")), 1);
    json_set_string(json_object_set(&root, SV_LIT("key")), key);
    json_set_number(json_object_set(&root, SV_LIT("exists")), (double)exists);
    JsonValue *arr = json_object_set(&root, SV_LIT("msgs"));
    json_set_array(arr);
    for (size_t i = 0; i < n; i++) {
        const MailSummary *m = &msgs[i];
        JsonValue *j = json_array_push(arr);
        json_set_object(j);
        json_set_number(json_object_set(j, SV_LIT("uid")), (double)m->uid);
        json_set_number(json_object_set(j, SV_LIT("seq")), (double)m->seq);
        strings_json(json_object_set(j, SV_LIT("flags")), &m->flags);
        json_set_number(json_object_set(j, SV_LIT("idate")), (double)m->internal_date);
        json_set_number(json_object_set(j, SV_LIT("size")), (double)m->size);
        json_set_string(json_object_set(j, SV_LIT("subject")), sv_of(&m->subject));
        addresses_json(json_object_set(j, SV_LIT("from")), &m->from);
        addresses_json(json_object_set(j, SV_LIT("to")), &m->to);
        json_set_number(json_object_set(j, SV_LIT("date")), (double)m->date);
        json_set_string(json_object_set(j, SV_LIT("mid")), sv_of(&m->message_id));
        json_set_bool(json_object_set(j, SV_LIT("att")), m->has_attachment);
    }
    write_snapshot(&path, &root);
    json_free(&root);
    str_free(&path);
}

bool mail_load_folder_snapshot(StrView email, MailFolderList *folders, long long *saved_at) {
    Str lower = mail_lower(email);
    Str path = snapshot_path("folders", sv_of(&lower));
    if (path.len == 0) {
        str_free(&lower);
        return false;
    }
    JsonValue root;
    json_init(&root);
    lock(&g_snapshot_mutex);
    const bool ok = read_snapshot(str_cstr(&path), &root) && sv_eq(jstr(&root, "key", ""), sv_of(&lower));
    mutex_unlock(&g_snapshot_mutex);
    str_free(&path);
    str_free(&lower);
    if (!ok) {
        json_free(&root);
        return false;
    }
    mail_folder_list_free(folders);
    const JsonValue *list = jget(&root, "folders");
    const size_t n = list && list->type == JSON_ARRAY ? list->len : 0;
    for (size_t i = 0; i < n; i++) {
        const JsonValue *j = &list->items[i];
        MailFolder f;
        mail_folder_init(&f);
        str_set(&f.raw, jstr(j, "raw", ""));
        str_set(&f.name, jstr(j, "name", ""));
        const StrView delim = jstr(j, "delim", "/");
        f.delim = delim.len == 0 ? '/' : delim.ptr[0];
        json_strings(j->type == JSON_OBJECT ? jget(j, "attrs") : NULL, &f.attrs);
        f.selectable = jbool(j, "selectable", true);
        str_set(&f.role, jstr(j, "role", ""));
        if (f.raw.len) array_push(folders, f);
        else mail_folder_free(&f);
    }
    *saved_at = double_to_ll(jnum(&root, "saved_at", 0));
    json_free(&root);
    return folders->len != 0;
}

void mail_save_folder_snapshot(StrView email, const MailFolder *folders, size_t n) {
    Str lower = mail_lower(email);
    Str path = snapshot_path("folders", sv_of(&lower));
    if (path.len == 0 || n == 0) {
        str_free(&path);
        str_free(&lower);
        return;
    }
    JsonValue root;
    json_init(&root);
    json_set_object(&root);
    json_set_number(json_object_set(&root, SV_LIT("v")), 1);
    json_set_string(json_object_set(&root, SV_LIT("key")), sv_of(&lower));
    json_set_number(json_object_set(&root, SV_LIT("saved_at")), (double)(long long)time(NULL));
    JsonValue *arr = json_object_set(&root, SV_LIT("folders"));
    json_set_array(arr);
    for (size_t i = 0; i < n; i++) {
        const MailFolder *f = &folders[i];
        JsonValue *j = json_array_push(arr);
        json_set_object(j);
        json_set_string(json_object_set(j, SV_LIT("raw")), sv_of(&f->raw));
        json_set_string(json_object_set(j, SV_LIT("name")), sv_of(&f->name));
        json_set_string(json_object_set(j, SV_LIT("delim")), sv_make(&f->delim, 1));
        strings_json(json_object_set(j, SV_LIT("attrs")), &f->attrs);
        json_set_bool(json_object_set(j, SV_LIT("selectable")), f->selectable);
        json_set_string(json_object_set(j, SV_LIT("role")), sv_of(&f->role));
    }
    write_snapshot(&path, &root);
    json_free(&root);
    str_free(&path);
    str_free(&lower);
}

#define MESSAGE_CACHE_MAX_BYTES ((uint64_t)256u << 20)  // trimmed (least recently used first) past this
static int g_message_saves = 0;                         // trims run every so many saves, not on each

// mail_data_dir()/cache/messages/<hash>.eml; "" without a data dir. The
// file's first two lines are the key and the Message-ID it was saved for.
static Str message_cache_path(StrView key, bool create_dir) {
    Str dir = mail_data_dir();
    if (dir.len == 0) return dir;
    if (create_dir) {
        make_dir_under(&dir, "/cache");
        make_dir_under(&dir, "/cache/messages");
    }
    Str path = path_plus(&dir, "/cache/messages/");
    str_appendf(&path, "%016llx.eml", (unsigned long long)fnv1a(key));
    str_free(&dir);
    return path;
}

typedef struct CacheFile {
    int64_t mtime;
    Str name;
    uint64_t size;
} CacheFile;

static int cache_file_cmp(const void *a, const void *b, void *ctx) {
    (void)ctx;
    const CacheFile *x = a, *y = b;
    if (x->mtime != y->mtime) return x->mtime < y->mtime ? -1 : 1;
    const int c = sv_cmp(sv_of(&x->name), sv_of(&y->name));
    if (c != 0) return c;
    return x->size < y->size ? -1 : x->size > y->size ? 1 : 0;
}

// Drops the least recently used files until the directory fits the cap.
static void trim_message_cache(StrView dir) {
    StrList names = STRLIST_INIT;
    Str d = str_from(dir);
    fs_list_dir(str_cstr(&d), &names);
    struct {
        CacheFile *items;
        size_t len, cap;
    } files = {NULL, 0, 0};
    uint64_t total = 0;
    for (size_t i = 0; i < names.len; i++) {
        Str full = str_from(dir);
        str_push(&full, '/');
        str_append(&full, sv_of(&names.items[i]));
        uint64_t size = 0;
        int64_t mtime = 0;
        if (fs_file_size(str_cstr(&full), &size) && fs_mtime_ns(str_cstr(&full), &mtime)) {
            CacheFile f = {mtime, full, size};
            array_push(&files, f);
            total += size;
        } else {
            str_free(&full);
        }
    }
    if (total > MESSAGE_CACHE_MAX_BYTES) {
        sort_stable(files.items, files.len, sizeof(CacheFile), cache_file_cmp, NULL);
        for (size_t i = 0; i < files.len; i++) {
            if (total <= MESSAGE_CACHE_MAX_BYTES * 3 / 4) break;  // some slack, so the next saves do not trim again
            fs_remove(str_cstr(&files.items[i].name));
            total -= files.items[i].size;
        }
    }
    for (size_t i = 0; i < files.len; i++) str_free(&files.items[i].name);
    array_free(&files);
    strlist_free(&names);
    str_free(&d);
}

bool mail_have_cached_message(StrView key) {
    Str path = message_cache_path(key, false);
    const bool ok = path.len && fs_kind(str_cstr(&path), true) != FS_NONE;
    str_free(&path);
    return ok;
}

/** @brief Sets `path`'s modification time to now (recently used). */
static void touch(const char *path) {
#if defined(_WIN32)
    const int n = MultiByteToWideChar(CP_UTF8, 0, path, -1, NULL, 0);
    if (n <= 0) return;
    wchar_t *w = xmalloc((size_t)n * sizeof(wchar_t));
    MultiByteToWideChar(CP_UTF8, 0, path, -1, w, n);
    _wutime(w, NULL);
    free(w);
#else
    utime(path, NULL);
#endif
}

bool mail_load_cached_message(StrView key, StrView message_id, Str *raw) {
    Str path = message_cache_path(key, false);
    if (path.len == 0) return false;
    Str data = STR_INIT;
    lock(&g_message_cache_mutex);
    const bool read = fs_read_file(str_cstr(&path), &data);
    if (read) touch(str_cstr(&path));
    mutex_unlock(&g_message_cache_mutex);
    str_free(&path);
    if (!read) {
        str_free(&data);
        return false;
    }
    const StrView dv = sv_of(&data);
    const size_t nl1 = sv_find_char(dv, '\n', 0);
    const size_t nl2 = nl1 == NPOS ? NPOS : sv_find_char(dv, '\n', nl1 + 1);
    bool ok = nl2 != NPOS && sv_eq(sv_make(dv.ptr, nl1), key);
    if (ok) {
        // A different Message-ID: the UID now names another message (the
        // mailbox's UIDVALIDITY changed), so this copy is no good.
        const StrView saved_id = sv_make(dv.ptr + nl1 + 1, nl2 - nl1 - 1);
        if (message_id.len && saved_id.len && !sv_eq(saved_id, message_id)) ok = false;
    }
    if (ok) {
        str_set(raw, sv_tail(dv, nl2 + 1));
        ok = raw->len != 0;
    }
    str_free(&data);
    return ok;
}

void mail_save_cached_message(StrView key, StrView message_id, StrView raw) {
    if (raw.len == 0 || sv_find_char(key, '\n', 0) != NPOS || sv_find_char(message_id, '\n', 0) != NPOS) return;
    Str path = message_cache_path(key, true);
    if (path.len == 0) return;
    Str data = str_from(key);
    str_push(&data, '\n');
    str_append(&data, message_id);
    str_push(&data, '\n');
    str_append(&data, raw);
    lock(&g_message_cache_mutex);
    write_private_file(str_cstr(&path), sv_of(&data));
    if (g_message_saves++ % 32 == 0) {
        const size_t slash = sv_rfind_char(sv_of(&path), '/');
        trim_message_cache(sv_make(path.ptr, slash == NPOS ? path.len : slash));
    }
    mutex_unlock(&g_message_cache_mutex);
    str_free(&data);
    str_free(&path);
}

void mail_oauth_client_free(MailOAuthClient *c) {
    str_free(&c->id);
    str_free(&c->secret);
}

bool mail_load_saved_oauth_client(StrView provider_id, MailOAuthClient *out) {
    Str path = data_path("/oauth_clients.json");
    JsonValue root;
    json_init(&root);
    const bool ok = read_json_object(str_cstr(&path), &root);
    str_free(&path);
    if (!ok) {
        json_free(&root);
        return false;
    }
    const JsonValue *c = jget_sv(&root, provider_id);
    str_set(&out->id, jstr(c, "client_id", ""));
    str_set(&out->secret, jstr(c, "client_secret", ""));
    json_free(&root);
    return out->id.len != 0;
}

bool mail_save_oauth_client(StrView provider_id, const MailOAuthClient *client, Str *error) {
    Str path = data_path("/oauth_clients.json");
    JsonValue root;
    json_init(&root);
    if (!(path.len && read_json_object(str_cstr(&path), &root))) json_set_object(&root);
    JsonValue *c = json_object_set(&root, provider_id);
    json_set_object(c);
    json_set_string(json_object_set(c, SV_LIT("client_id")), sv_of(&client->id));
    if (client->secret.len) json_set_string(json_object_set(c, SV_LIT("client_secret")), sv_of(&client->secret));
    Str text = STR_INIT;
    json_dump(&text, &root);
    str_push(&text, '\n');
    const bool ok = path.len && write_private_file(str_cstr(&path), sv_of(&text));
    if (!ok && error) {
        str_set_cstr(error, "cannot write ");
        str_append(error, sv_of(&path));
    }
    str_free(&text);
    json_free(&root);
    str_free(&path);
    return ok;
}

bool mail_have_oauth_client(StrView provider_id) {
    MailOAuthClient c = {STR_INIT, STR_INIT};
    const MailOAuthProvider *p = mail_oauth_provider_by_id(provider_id);
    const bool saved = mail_load_saved_oauth_client(provider_id, &c) && (!p || !p->needs_secret || c.secret.len);
    mail_oauth_client_free(&c);
    return saved || mail_has_builtin_oauth_client(provider_id);
}

void mail_fill_oauth_client(MailAccount *a) {
    if (a->oauth_client_id.len || a->oauth_provider.len == 0) return;
    MailOAuthClient c = {STR_INIT, STR_INIT};
    if (mail_load_saved_oauth_client(sv_of(&a->oauth_provider), &c)) {
        str_move(&a->oauth_client_id, &c.id);
        str_move(&a->oauth_client_secret, &c.secret);
    } else {
        mail_fill_builtin_oauth_client(a);
    }
    mail_oauth_client_free(&c);
}

bool mail_parse_google_client_json(StrView text, MailOAuthClient *out, Str *error) {
    JsonValue root;
    json_init(&root);
    if (!json_parse(text, &root) || root.type != JSON_OBJECT) {
        set_error(error, "that file is not JSON");
        json_free(&root);
        return false;
    }
    if (jget(&root, "web") && !jget(&root, "installed")) {
        set_error(error, "that client is a \"Web application\" -- mep needs a \"Desktop app\" client (Google Auth "
                         "Platform > Clients > Create client > Desktop app)");
        json_free(&root);
        return false;
    }
    const JsonValue *c = jget(&root, "installed");
    Str id = mail_trim(jstr(c, "client_id", ""));
    Str secret = mail_trim(jstr(c, "client_secret", ""));
    str_move(&out->id, &id);
    str_move(&out->secret, &secret);
    json_free(&root);
    if (out->id.len == 0 || out->secret.len == 0) {
        set_error(error, "no client_id/client_secret in that file (is it the JSON Google offers to download for a "
                         "client?)");
        return false;
    }
    return true;
}

Str mail_find_google_client_json(void) {
    Str home = STR_INIT;
    const char *h = getenv("HOME");
#if defined(_WIN32)
    if (!h || !*h) h = getenv("USERPROFILE");
#endif
    if (h && *h) str_set_cstr(&home, h);
    if (home.len == 0) return home;
    Str dir = path_plus(&home, "/Downloads");
    str_free(&home);
    StrList names = STRLIST_INIT;
    fs_list_dir(str_cstr(&dir), &names);
    Str best = STR_INIT;
    int64_t best_time = 0;
    for (size_t i = 0; i < names.len; i++) {
        const StrView name = sv_of(&names.items[i]);
        if (!starts_with_c(name, "client_secret_") || !sv_eq_cstr(path_extension(name), "json")) continue;
        Str full = str_from(sv_of(&dir));
        str_push(&full, '/');
        str_append(&full, name);
        int64_t t = 0;
        if (!fs_mtime_ns(str_cstr(&full), &t)) t = INT64_MIN;
        if (best.len == 0 || t > best_time) {
            str_move(&best, &full);
            best_time = t;
        }
        str_free(&full);
    }
    strlist_free(&names);
    str_free(&dir);
    return best;
}

Str mail_log_path(void) { return data_path("/mail.log"); }

void mail_log(StrView line) {
    lock(&g_log_mutex);
    Str path = mail_log_path();
    if (path.len) {
        uint64_t size = 0;
        if (fs_file_size(str_cstr(&path), &size) && size > 256 * 1024) {
            Str old = path_plus(&path, ".1");
            fs_rename(str_cstr(&path), str_cstr(&old));  // keep one old log, small
            str_free(&old);
        }
        char stamp[32];
        const time_t now = time(NULL);
        struct tm tm;
        memset(&tm, 0, sizeof(tm));
        localtime_r(&now, &tm);
        strftime(stamp, sizeof(stamp), "%Y-%m-%d %H:%M:%S", &tm);
        Str text = str_from_cstr(stamp);
        str_append_cstr(&text, "  ");
        str_append(&text, line);
        str_push(&text, '\n');
        if (fs_append_file(str_cstr(&path), sv_of(&text))) chmod_private(str_cstr(&path));
        str_free(&text);
    }
    str_free(&path);
    mutex_unlock(&g_log_mutex);
}

// --- The vault ---------------------------------------------------------------

#define VAULT_ITERATIONS 600000u  // OWASP's 2023 figure for PBKDF2-HMAC-SHA256
static const char kVaultAad[] = "mep-mail-vault-v1";

typedef struct VaultState {
    bool unlocked;
    Str key;  // 32 bytes, only while unlocked
    Str salt;
    uint32_t iterations;
    StrMap items;  // lower-cased email -> Str secret
    bool items_ready;
} VaultState;

static VaultState g_vault = {false, STR_INIT, STR_INIT, VAULT_ITERATIONS, {{0}}, false};

static void vault_items_ready(void) {
    if (!g_vault.items_ready) {
        strmap_init(&g_vault.items, sizeof(Str));
        g_vault.items_ready = true;
    }
}

static void vault_items_clear(void) {
    vault_items_ready();
    for (size_t i = 0; i < strmap_len(&g_vault.items); i++) {
        Str *v = strmap_value_at(&g_vault.items, i);
        mail_wipe(v);
        str_free(v);
    }
    strmap_clear(&g_vault.items);
}

static Str vault_path(void) { return data_path("/vault.json"); }

static StrView key_view(void) { return sv_of(&g_vault.key); }

// Seals and writes the whole vault (caller holds the lock): a fresh nonce
// every time, temp file + rename so a crash never leaves half a vault.
static bool vault_write_locked(Str *error) {
    vault_items_ready();
    JsonValue inner;
    json_init(&inner);
    json_set_object(&inner);
    JsonValue *items = json_object_set(&inner, SV_LIT("items"));
    json_set_object(items);
    size_t *order = strmap_sorted_order(&g_vault.items);  // std::map's key order, as before
    for (size_t i = 0; i < strmap_len(&g_vault.items); i++) {
        const size_t e = order[i];
        json_set_string(json_object_set(items, strmap_key_at(&g_vault.items, e)),
                        sv_of(strmap_value_at(&g_vault.items, e)));
    }
    free(order);
    Str plain = STR_INIT;
    json_dump(&plain, &inner);
    json_free(&inner);
    Str nonce = STR_INIT;
    if (!mail_secure_random(12, &nonce)) {
        mail_wipe(&plain);
        str_free(&plain);
        str_free(&nonce);
        set_error(error, "no secure random source");
        return false;
    }
    Str sealed = mail_aead_seal(key_view(), sv_of(&nonce), sv_of(&plain), svc(kVaultAad));
    mail_wipe(&plain);
    str_free(&plain);
    JsonValue outer;
    json_init(&outer);
    json_set_object(&outer);
    json_set_number(json_object_set(&outer, SV_LIT("version")), 1);
    json_set_string(json_object_set(&outer, SV_LIT("kdf")), SV_LIT("pbkdf2-sha256"));
    json_set_number(json_object_set(&outer, SV_LIT("iterations")), (double)g_vault.iterations);
    Str b = mail_base64_encode(sv_of(&g_vault.salt), 0);
    json_set_string(json_object_set(&outer, SV_LIT("salt")), sv_of(&b));
    str_free(&b);
    json_set_string(json_object_set(&outer, SV_LIT("cipher")), SV_LIT("chacha20-poly1305"));
    b = mail_base64_encode(sv_of(&nonce), 0);
    json_set_string(json_object_set(&outer, SV_LIT("nonce")), sv_of(&b));
    str_free(&b);
    b = mail_base64_encode(sv_of(&sealed), 0);
    json_set_string(json_object_set(&outer, SV_LIT("data")), sv_of(&b));
    str_free(&b);
    str_free(&sealed);
    str_free(&nonce);
    Str text = STR_INIT;
    json_dump(&text, &outer);
    str_push(&text, '\n');
    json_free(&outer);
    Str path = vault_path();
    bool ok = false;
    if (path.len == 0) {
        set_error(error, "no data directory for the mail vault");
    } else {
        Str tmp = path_plus(&path, ".tmp");
        if (!fs_write_file(str_cstr(&tmp), sv_of(&text))) {
            if (error) {
                str_set_cstr(error, "cannot write ");
                str_append(error, sv_of(&tmp));
            }
        } else {
            chmod_private(str_cstr(&tmp));
            remove(str_cstr(&path));
            if (rename(str_cstr(&tmp), str_cstr(&path)) != 0) {
                if (error) {
                    str_set_cstr(error, "cannot replace ");
                    str_append(error, sv_of(&path));
                }
            } else {
                ok = true;
            }
        }
        str_free(&tmp);
    }
    str_free(&path);
    str_free(&text);
    return ok;
}

bool mail_vault_exists(void) {
    Str path = vault_path();
    const bool ok = path.len && readable(str_cstr(&path));
    str_free(&path);
    return ok;
}

bool mail_vault_unlocked(void) {
    lock(&g_vault_mutex);
    const bool u = g_vault.unlocked;
    mutex_unlock(&g_vault_mutex);
    return u;
}

static void vault_error(Str *error, const Str *path, const char *what) {
    if (!error) return;
    str_set(error, sv_of(path));
    str_append_cstr(error, what);
}

bool mail_vault_unlock(StrView passphrase, bool create, Str *error) {
    Str path = vault_path();
    Str text = STR_INIT;
    if (!(path.len && fs_read_file(str_cstr(&path), &text))) str_clear(&text);
    if (text.len == 0) {
        str_free(&text);
        str_free(&path);
        if (!create) {
            set_error(error, "there is no mail vault yet");
            return false;
        }
        Str salt = STR_INIT;
        if (!mail_secure_random(16, &salt)) {
            str_free(&salt);
            set_error(error, "no secure random source");
            return false;
        }
        Str key = mail_pbkdf2_sha256(passphrase, sv_of(&salt), VAULT_ITERATIONS, 32);
        lock(&g_vault_mutex);
        str_move(&g_vault.salt, &salt);
        g_vault.iterations = VAULT_ITERATIONS;
        mail_wipe(&g_vault.key);
        str_set(&g_vault.key, sv_of(&key));
        vault_items_clear();
        g_vault.unlocked = true;
        mail_wipe(&key);
        str_free(&key);
        const bool ok = vault_write_locked(error);
        mutex_unlock(&g_vault_mutex);
        return ok;
    }
    JsonValue outer;
    json_init(&outer);
    if (!json_parse(sv_of(&text), &outer) || outer.type != JSON_OBJECT || jint(&outer, "version", 0) != 1 ||
        !sv_eq_cstr(jstr(&outer, "cipher", ""), "chacha20-poly1305")) {
        vault_error(error, &path, " is not a mail vault this mep can read");
        json_free(&outer);
        str_free(&text);
        str_free(&path);
        return false;
    }
    str_free(&text);
    Str salt = mail_base64_decode(jstr(&outer, "salt", ""));
    const double iter = jnum(&outer, "iterations", 0.0);
    Str nonce = mail_base64_decode(jstr(&outer, "nonce", ""));
    Str sealed = mail_base64_decode(jstr(&outer, "data", ""));
    json_free(&outer);
    bool ok = false;
    // A file that asks for a trivially cheap derivation was not written by mep.
    if (salt.len < 16 || nonce.len != 12 || iter < 100000 || iter > 50000000) {
        vault_error(error, &path, " is damaged");
    } else {
        const uint32_t iterations = (uint32_t)iter;
        Str key = mail_pbkdf2_sha256(passphrase, sv_of(&salt), iterations, 32);
        Str plain = STR_INIT;
        if (!mail_aead_open(sv_of(&key), sv_of(&nonce), sv_of(&sealed), svc(kVaultAad), &plain)) {
            set_error(error, "wrong passphrase (or the vault file was altered)");
        } else {
            JsonValue inner;
            json_init(&inner);
            const bool parsed = json_parse(sv_of(&plain), &inner) && inner.type == JSON_OBJECT;
            mail_wipe(&plain);
            if (!parsed) {
                vault_error(error, &path, " is damaged");
            } else {
                lock(&g_vault_mutex);
                vault_items_clear();
                const JsonValue *items = jget(&inner, "items");
                if (items && items->type == JSON_OBJECT) {
                    for (size_t i = 0; i < items->nmembers; i++) {
                        // std::map assignment: a repeated key keeps the last value.
                        Str *slot = strmap_put(&g_vault.items, sv_of(&items->members[i].key), NULL);
                        mail_wipe(slot);
                        str_set(slot, json_as_string(&items->members[i].value));
                    }
                }
                str_set(&g_vault.salt, sv_of(&salt));
                g_vault.iterations = iterations;
                mail_wipe(&g_vault.key);
                str_set(&g_vault.key, sv_of(&key));
                g_vault.unlocked = true;
                mutex_unlock(&g_vault_mutex);
                ok = true;
            }
            json_free(&inner);
        }
        mail_wipe(&key);
        str_free(&key);
        str_free(&plain);
    }
    str_free(&salt);
    str_free(&nonce);
    str_free(&sealed);
    str_free(&path);
    return ok;
}

void mail_vault_lock(void) {
    lock(&g_vault_mutex);
    mail_wipe(&g_vault.key);
    vault_items_clear();
    g_vault.unlocked = false;
    mutex_unlock(&g_vault_mutex);
}

#if defined(__APPLE__)

static Str keychain_label(const MailAccount *a) {
    Str l = str_from_cstr("mep mail: ");
    str_append(&l, sv_of(&a->email));
    return l;
}

// What this process already read from (or wrote to) the Keychain, so only
// the first read can ask -- the rest of the session's connections, each a
// worker resolving the secret, reuse it. g_keychain_mutex also serializes
// whole reads: workers starting together wait for the one dialog instead
// of each showing their own.
static StrMap g_keychain_cache;   // lower-cased email -> Str
static StrMap g_keychain_denied;  // lower-cased email -> int64_t (monotonic ns)
static bool g_keychain_maps_ready = false;

static void keychain_maps(void) {
    if (g_keychain_maps_ready) return;
    strmap_init(&g_keychain_cache, sizeof(Str));
    strmap_init(&g_keychain_denied, sizeof(int64_t));
    g_keychain_maps_ready = true;
}

static void cache_keychain_secret(const MailAccount *a, StrView secret) {
    keychain_maps();
    Str key = mail_lower(sv_of(&a->email));
    Str *slot = strmap_put(&g_keychain_cache, sv_of(&key), NULL);
    mail_wipe(slot);
    str_set(slot, secret);
    strmap_remove(&g_keychain_denied, sv_of(&key), NULL);
    str_free(&key);
}

static void forget_keychain_secret(const MailAccount *a) {
    lock(&g_keychain_mutex);
    keychain_maps();
    Str key = mail_lower(sv_of(&a->email));
    Str old = STR_INIT;
    if (strmap_remove(&g_keychain_cache, sv_of(&key), &old)) {
        mail_wipe(&old);
        str_free(&old);
    }
    str_free(&key);
    mutex_unlock(&g_keychain_mutex);
}

// Replaces any existing item (one only mep can read once rewritten).
static bool mac_keychain_write_locked(const MailAccount *a, StrView secret, Str *error, bool interactive) {
    const StrView email = sv_of(&a->email);
    MailKeychainStatus del = mail_keychain_delete(svc(kService), email, false);
    // Made by another mep build, or by the `security` command (older mep):
    // macOS asks once before an item that does not trust this build goes.
    if (del == MAIL_KEYCHAIN_DENIED && interactive) del = mail_keychain_delete(svc(kService), email, true);
    (void)del;
    // Silently first; macOS may want the user's permission before an app
    // adds to the login keychain, which only an interactive save asks for.
    Str label = keychain_label(a);
    MailKeychainStatus st = mail_keychain_add(svc(kService), email, sv_of(&label), secret, false);
    if (st == MAIL_KEYCHAIN_DENIED && interactive) st = mail_keychain_add(svc(kService), email, sv_of(&label), secret, true);
    str_free(&label);
    if (st != MAIL_KEYCHAIN_OK) {
        set_error(error, st == MAIL_KEYCHAIN_DENIED ? "the Keychain is locked or asked for permission"
                                                    : "the Keychain refused to save the password");
        return false;
    }
    cache_keychain_secret(a, secret);
    return true;
}

static bool mac_keychain_write(const MailAccount *a, StrView secret, Str *error, bool interactive) {
    lock(&g_keychain_mutex);
    const bool ok = mac_keychain_write_locked(a, secret, error, interactive);
    mutex_unlock(&g_keychain_mutex);
    return ok;
}

static void not_allowed(Str *error, const MailAccount *a) {
    if (!error) return;
    str_set_cstr(error, "access to the Keychain item for ");
    str_append(error, sv_of(&a->email));
    str_append_cstr(error, " was not allowed");
}

static Str mac_keychain_read(const MailAccount *a, Str *error) {
    lock(&g_keychain_mutex);
    keychain_maps();
    Str key = mail_lower(sv_of(&a->email));
    Str out = STR_INIT;
    const Str *cached = strmap_get(&g_keychain_cache, sv_of(&key));
    const int64_t *denied = strmap_get(&g_keychain_denied, sv_of(&key));
    if (cached) {
        str_set(&out, sv_of(cached));
    } else if (denied && time_monotonic_ns() - *denied < 30LL * 1000000000LL) {
        // Just refused: the workers that queued behind that dialog don't each reopen it.
        not_allowed(error, a);
    } else {
        Str secret = STR_INIT;
        bool ours = false;
        MailKeychainStatus st = mail_keychain_read(svc(kService), sv_of(&a->email), false, &secret, &ours);
        if (st == MAIL_KEYCHAIN_DENIED) {
            // Made by another build of mep (an ad-hoc signed binary is a new program
            // to macOS after every rebuild or install) or by the `security` command
            // (older mep): one dialog, then cached for the session, and rewritten so
            // it trusts this build alone.
            st = mail_keychain_read(svc(kService), sv_of(&a->email), true, &secret, &ours);
            if (st == MAIL_KEYCHAIN_OK) {
                if (!ours) mac_keychain_write_locked(a, sv_of(&secret), NULL, false);
                cache_keychain_secret(a, sv_of(&secret));
                str_move(&out, &secret);
            } else {
                if (st == MAIL_KEYCHAIN_DENIED) *(int64_t *)strmap_put(&g_keychain_denied, sv_of(&key), NULL) = time_monotonic_ns();
                if (st == MAIL_KEYCHAIN_DENIED) not_allowed(error, a);
                else set_error(error, "the Keychain could not be read");
            }
        } else if (st == MAIL_KEYCHAIN_OK) {
            // Readable but not marked as mep's own: re-create it so it trusts mep alone.
            if (!ours) mac_keychain_write_locked(a, sv_of(&secret), NULL, false);
            cache_keychain_secret(a, sv_of(&secret));
            str_move(&out, &secret);
        } else if (error) {
            str_set_cstr(error, "no password for ");
            str_append(error, sv_of(&a->email));
            str_append_cstr(error, " in the Keychain (run :MailSetup)");
        }
        mail_wipe(&secret);
        str_free(&secret);
    }
    str_free(&key);
    mutex_unlock(&g_keychain_mutex);
    return out;
}

#endif

Str mail_keychain_name(void) {
#if defined(__APPLE__)
    return str_from_cstr("the macOS Keychain");
#elif defined(_WIN32)
    return str_from_cstr("a DPAPI-encrypted file");
#else
    return str_from_cstr(platform_program_on_path("secret-tool") ? "the Secret Service keyring" : "a private file");
#endif
}

static void no_saved_password(Str *error, const MailAccount *a, const char *where) {
    if (!error) return;
    str_set_cstr(error, "no saved password for ");
    str_append(error, sv_of(&a->email));
    str_append_cstr(error, where);
}

static void not_plain_email(Str *error, const MailAccount *a) {
    if (!error) return;
    str_set_cstr(error, "\"");
    str_append(error, sv_of(&a->email));
    str_append_cstr(error, "\" is not a plain email address");
}

Str mail_resolve_secret(const MailAccount *a, Str *error) {
    const StrView kind = sv_of(&a->secret);
    if (sv_eq_cstr(kind, "command")) {
        if (a->secret_command.len == 0) {
            if (error) {
                str_set_cstr(error, "account ");
                str_append(error, sv_of(&a->id));
                str_append_cstr(error, " has secret = \"command\" but no secret_command");
            }
            return str_from_cstr("");
        }
        const char *argv[4];
        shell_argv(str_cstr(&a->secret_command), argv);
        MailProcResult p;
        mail_proc_result_init(&p);
        run_argv(argv, sv_make("", 0), 60000, NULL, &p);
        Str s = str_from(first_line(sv_of(&p.out)));
        if (!p.spawned || p.exit_code != 0 || s.len == 0) {
            if (error) {
                Str why = mail_trim(first_line(p.err.len == 0 ? sv_of(&p.out) : sv_of(&p.err)));
                str_set_cstr(error, "secret_command failed: ");
                str_append(error, sv_of(&why));
                str_free(&why);
            }
            mail_wipe(&s);
            str_clear(&s);
        }
        mail_wipe(&p.out);
        mail_proc_result_free(&p);
        return s;
    }
    if (sv_eq_cstr(kind, "vault")) {
        Str out = STR_INIT;
        lock(&g_vault_mutex);
        if (!g_vault.unlocked) {
            set_error(error, "the mail vault is locked (:Mail asks for its passphrase)");
        } else {
            vault_items_ready();
            Str key = mail_lower(sv_of(&a->email));
            const Str *item = strmap_get(&g_vault.items, sv_of(&key));
            str_free(&key);
            if (!item || item->len == 0) no_saved_password(error, a, " in the mail vault (run :MailSetup)");
            else str_set(&out, sv_of(item));
        }
        mutex_unlock(&g_vault_mutex);
        return out;
    }
    if (sv_eq_cstr(kind, "file")) {
        // Plain files are what older versions wrote; the editor moves them
        // into the vault as soon as it can (MailUi::MigratePlainSecrets).
        Str s = read_secret_file(a, false);
        if (s.len == 0) no_saved_password(error, a, " (run :MailSetup)");
        return s;
    }
    if (!mail_is_plain_email(sv_of(&a->email))) {
        not_plain_email(error, a);
        return str_from_cstr("");
    }
    // keychain
#if defined(__APPLE__)
    return mac_keychain_read(a, error);
#elif defined(_WIN32)
    Str s = read_secret_file(a, true);
    if (s.len == 0) no_saved_password(error, a, " (run :MailSetup)");
    return s;
#else
    if (platform_program_on_path("secret-tool")) {
        const char *argv[] = {"secret-tool", "lookup", "service", kService, "account", str_cstr(&a->email), NULL};
        MailProcResult p;
        mail_proc_result_init(&p);
        run_argv(argv, sv_make("", 0), 30000, NULL, &p);
        Str s = str_from(first_line(sv_of(&p.out)));
        const bool ok = p.exit_code == 0 && s.len != 0;
        mail_wipe(&p.out);
        mail_proc_result_free(&p);
        if (ok) return s;
        str_free(&s);
    }
    Str s = read_secret_file(a, false);
    if (s.len == 0) no_saved_password(error, a, " (run :MailSetup)");
    return s;
#endif
}

bool mail_store_secret(const MailAccount *a, StrView secret, Str *error, bool interactive) {
    const StrView kind = sv_of(&a->secret);
    if (sv_eq_cstr(kind, "command")) return true;
    if (sv_eq_cstr(kind, "vault")) {
        lock(&g_vault_mutex);
        bool ok = false;
        if (!g_vault.unlocked) {
            set_error(error, "the mail vault is locked");
        } else {
            vault_items_ready();
            Str key = mail_lower(sv_of(&a->email));
            Str *slot = strmap_put(&g_vault.items, sv_of(&key), NULL);
            mail_wipe(slot);
            str_set(slot, secret);
            str_free(&key);
            ok = vault_write_locked(error);
        }
        mutex_unlock(&g_vault_mutex);
        return ok;
    }
    if (sv_eq_cstr(kind, "file")) return write_secret_file(a, secret, false, error);
    if (!mail_is_plain_email(sv_of(&a->email))) {
        not_plain_email(error, a);
        return false;
    }
#if defined(__APPLE__)
    return mac_keychain_write(a, secret, error, interactive);
#else
    // Only the macOS keychain path can prompt, so everywhere else this
    // is deliberately unused.
    (void)interactive;
#if defined(_WIN32)
    return write_secret_file(a, secret, true, error);
#else
    if (platform_program_on_path("secret-tool")) {
        Str label = str_from_cstr("--label=mep mail ");
        str_append(&label, sv_of(&a->email));
        const char *argv[] = {"secret-tool", "store", str_cstr(&label), "service", kService, "account",
                              str_cstr(&a->email), NULL};
        MailProcResult p;
        mail_proc_result_init(&p);
        run_argv(argv, secret, 60000, NULL, &p);
        const bool ok = p.exit_code == 0;
        mail_proc_result_free(&p);
        str_free(&label);
        if (ok) return true;
    }
    return write_secret_file(a, secret, false, error);
#endif
#endif
}

void mail_remove_plain_secret_file(const MailAccount *account) {
    Str path = secret_file_path(account);
    uint64_t remaining = 0;
    if (path.len && fs_file_size(str_cstr(&path), &remaining)) {
        FILE *file = fopen(str_cstr(&path), "r+b");
        if (file) {
            const char zeros[4096] = {0};
            while (remaining) {
                size_t size = remaining < sizeof(zeros) ? (size_t)remaining : sizeof(zeros);
                if (fwrite(zeros, 1, size, file) != size) break;
                remaining -= size;
            }
            fclose(file);
        }
        fs_remove(str_cstr(&path));
    }
    str_free(&path);
}

void mail_forget_secret(const MailAccount *a) {
    Str path = secret_file_path(a);
    remove(str_cstr(&path));
    str_free(&path);
    if (sv_eq_cstr(sv_of(&a->secret), "vault")) {
        lock(&g_vault_mutex);
        vault_items_ready();
        Str key = mail_lower(sv_of(&a->email));
        if (g_vault.unlocked && strmap_get(&g_vault.items, sv_of(&key))) {
            Str old = STR_INIT;
            strmap_remove(&g_vault.items, sv_of(&key), &old);
            mail_wipe(&old);
            str_free(&old);
            vault_write_locked(NULL);
        }
        str_free(&key);
        mutex_unlock(&g_vault_mutex);
        return;
    }
    if (!mail_is_plain_email(sv_of(&a->email))) return;
    if (!sv_eq_cstr(sv_of(&a->secret), "keychain")) return;
#if defined(__APPLE__)
    forget_keychain_secret(a);
    if (mail_keychain_delete(svc(kService), sv_of(&a->email), false) == MAIL_KEYCHAIN_DENIED) {
        mail_keychain_delete(svc(kService), sv_of(&a->email), true);
    }
#elif !defined(_WIN32)
    if (platform_program_on_path("secret-tool")) {
        const char *argv[] = {"secret-tool", "clear", "service", kService, "account", str_cstr(&a->email), NULL};
        MailProcResult p;
        mail_proc_result_init(&p);
        run_argv(argv, sv_make("", 0), 30000, NULL, &p);
        mail_proc_result_free(&p);
    }
#endif
}

// --- IMAP ---------------------------------------------------------------

static void auth_config(Str *c, const MailLogin *s) {
    const StrView login = mail_account_login(&s->account);
    if (mail_account_uses_oauth(&s->account)) {
        config_line(c, "user", login);
        config_line(c, "oauth2-bearer", sv_of(&s->secret));
    } else {
        Str up = str_from(login);
        str_push(&up, ':');
        str_append(&up, sv_of(&s->secret));
        config_line(c, "user", sv_of(&up));
        mail_wipe(&up);
        str_free(&up);
    }
}

static void tls_config(Str *c, const MailAccount *a, StrView url) {
    // Plain-text schemes upgrade with STARTTLS, and must (ssl-reqd) unless
    // the account is explicitly a local, unencrypted one (a test server,
    // Proton Bridge).
    if (a->insecure) return;
    if (starts_with_c(url, "imap://") || starts_with_c(url, "smtp://")) str_append_cstr(c, "ssl-reqd\n");
}

static StrView first_tagged_failure(const MailImapResponseList *rs) {
    for (size_t i = 0; i < rs->len; i++) {
        const MailImapResponse *r = &rs->items[i];
        const StrView tag = sv_of(&r->tag);
        if (sv_eq_cstr(tag, "*") || sv_eq_cstr(tag, "+") || r->values.len == 0) continue;
        const StrView v = sv_of(&r->values.items[0].text);
        if (starts_with_c(v, "NO") || starts_with_c(v, "BAD")) return v;
    }
    return sv_make("", 0);
}

Str mail_describe_curl_failure(int exit_code, StrView stderr_text, const MailAccount *a) {
    Str why = STR_INIT;
    switch (exit_code) {
        case 6:
            str_set_cstr(&why, "cannot resolve ");
            str_append(&why, sv_of(&a->imap_host));
            str_append_cstr(&why, " (offline?)");
            break;
        case 7: str_set_cstr(&why, "cannot connect to the mail server (offline, or blocked port?)"); break;
        case 28: str_set_cstr(&why, "the mail server timed out"); break;
        case 35: str_set_cstr(&why, "TLS handshake failed"); break;
        case 51:
        case 60: str_set_cstr(&why, "the server's certificate could not be verified"); break;
        case 67:
            str_set_cstr(&why, "login refused for ");
            str_append(&why, mail_account_login(a));
            if (mail_account_uses_oauth(a)) {
                str_append_cstr(&why, " -- the sign-in token was not accepted; run :MailSignIn to sign in again");
            } else if (sv_eq_cstr(sv_of(&a->provider), "gmail")) {
                str_append_cstr(&why, " -- Gmail does not take your Google password here: sign in with the browser "
                                      "instead (:MailSetup google), or use an app password");
            } else {
                str_append_cstr(&why, " -- check the password (most providers need an app password for IMAP)");
            }
            break;
        case 78: str_set_cstr(&why, "no such mailbox or message"); break;
        case 55:
        case 56: str_set_cstr(&why, "the connection broke"); break;
        case 9: str_set_cstr(&why, "access denied by the server"); break;
        case 21: str_set_cstr(&why, "the server rejected the command"); break;
        default: str_appendf(&why, "curl exited with code %d", exit_code); break;
    }
    StrView detail = sv_trim(stderr_text);
    const size_t nl = sv_find_char(detail, '\n', 0);
    if (nl != NPOS) detail.len = nl;
    if (detail.len && exit_code != 67 && exit_code != 21) {
        str_append_cstr(&why, " (");
        str_append(&why, detail);
        str_push(&why, ')');
    }
    return why;
}

// "insecure" (no TLS) is for a server on this machine (a test server,
// Proton Bridge); over a network it would send the password in clear.
static bool plaintext_refused(const MailAccount *a, StrView host, Str *error) {
    if (!a->insecure || mail_is_loopback_host(host)) return false;
    if (error) {
        str_set_cstr(error, "refusing an unencrypted connection to ");
        str_append(error, host);
        str_append_cstr(error, " -- \"insecure\" is only allowed for servers on this computer (127.0.0.1 / localhost)");
    }
    return true;
}

void mail_imap_result_free(MailImapResult *r) {
    str_free(&r->error);
    mail_curl_trace_free(&r->trace);
    mail_imap_response_list_free(&r->responses);
    str_free(&r->body);
    r->ok = false;
}

/** @brief "UID FETCH" / "LIST" / "FETCH-URL" ...: each step's command verb only, for the log. */
static void step_verbs(Str *what, const MailImapStep *steps, size_t n) {
    for (size_t i = 0; i < n; i++) {
        const StrView req = steps[i].request;
        Str verb = STR_INIT;
        if (req.len == 0) {
            str_set_cstr(&verb, "FETCH-URL");
        } else {
            const size_t sp = sv_find_char(req, ' ', 0);
            str_set(&verb, sp == NPOS ? req : sv_make(req.ptr, sp));
        }
        if ((sv_eq_cstr(sv_of(&verb), "UID") || sv_eq_cstr(sv_of(&verb), "uid")) && req.len > 4) {
            const size_t sp = sv_find_char(req, ' ', 4);
            str_set_cstr(&verb, "UID ");
            str_append(&verb, sp == NPOS ? sv_tail(req, 4) : sv_make(req.ptr + 4, sp - 4));
        }
        if (what->len) str_append_cstr(what, " + ");
        str_append(what, sv_of(&verb));
        str_free(&verb);
    }
}

void mail_run_imap(const MailLogin *s, const MailImapStep *steps, size_t n, bool traced, const MailCancel *cancel,
                   int timeout_ms, MailImapResult *r) {
    if (plaintext_refused(&s->account, sv_of(&s->account.imap_host), &r->error)) return;
    if (n == 0) {
        r->ok = true;
        return;
    }
    // A pooled connection of mep's own first (mail_imap.h); curl otherwise.
    if (mail_run_imap_native(s, steps, n, traced, cancel, timeout_ms, r)) return;
    mail_imap_result_free(r);
    memset(r, 0, sizeof(*r));
    Str config = STR_INIT;
    for (size_t i = 0; i < n; i++) {
        const MailImapStep *st = &steps[i];
        if (i > 0) str_append_cstr(&config, "next\n");
        Str url = mail_imap_url(&s->account, st->mailbox);
        str_append(&url, st->url_suffix);
        auth_config(&config, s);
        tls_config(&config, &s->account, sv_of(&url));
        config_line(&config, "url", sv_of(&url));
        if (st->request.len) config_line(&config, "request", st->request);
        if (traced) config_line(&config, "output", svc(null_device()));
        str_append_cstr(&config, "connect-timeout = 20\n");
        str_free(&url);
    }
    const char *argv_traced[] = {curl_program(), "-sS", "-K", "-", "--trace", "-", NULL};
    const char *argv_plain[] = {curl_program(), "-sS", "-K", "-", NULL};
    const int64_t started = now_ms();
    MailProcResult p;
    mail_proc_result_init(&p);
    run_argv(traced ? argv_traced : argv_plain, sv_of(&config), timeout_ms, cancel, &p);
    mail_wipe(&config);
    str_free(&config);
    if (traced) {
        mail_parse_curl_trace(sv_of(&p.out), &r->trace);
        mail_parse_imap_stream(sv_of(&r->trace.received), &r->responses);
    } else {
        str_move(&r->body, &p.out);
    }
    {
        // Timings for :MailLog -- each step's command verb only (never a search term or a secret).
        Str what = STR_INIT;
        step_verbs(&what, steps, n);
        const int64_t ms = now_ms() - started;
        // Gmail tags its answers [THROTTLED] while it holds each command
        // of a busy account back (seconds apiece) -- worth knowing when
        // mail is slow.
        const size_t bytes = traced ? r->trace.received.len : r->body.len;
        const bool throttled = traced && sv_find(sv_of(&r->trace.received), SV_LIT("[THROTTLED]"), 0) != NPOS;
        Str line = str_from_cstr("imap ");
        str_append(&line, sv_of(&what));
        str_appendf(&line, ": %lld ms, %zu KB", (long long)ms, bytes / 1024);
        if (throttled) str_append_cstr(&line, ", server throttling");
        if (p.exit_code != 0) str_appendf(&line, ", curl exit %d", p.exit_code);
        mail_log(sv_of(&line));
        str_free(&line);
        str_free(&what);
    }
    if (!p.spawned) {
        str_set_cstr(&r->error, "could not run curl (is it installed?)");
    } else if (p.cancelled) {
        str_set_cstr(&r->error, "cancelled");
    } else if (p.timed_out) {
        str_set_cstr(&r->error, "the mail server timed out");
    } else if (p.exit_code != 0) {
        Str why = mail_describe_curl_failure(p.exit_code, sv_of(&p.err), &s->account);
        str_move(&r->error, &why);
        const StrView server = first_tagged_failure(&r->responses);
        if (sv_find(server, SV_LIT("Application-specific password required"), 0) != NPOS) {
            // Gmail with 2-Step Verification: the account password is never accepted over IMAP.
            str_set_cstr(&r->error, "login refused for ");
            str_append(&r->error, mail_account_login(&s->account));
            str_append_cstr(&r->error, " -- Google wants an app password, not your account password: make one at "
                                       "https://myaccount.google.com/apppasswords (or sign in with the browser: "
                                       ":MailSetup google)");
        } else if (server.len) {
            str_append_cstr(&r->error, ": ");
            str_append(&r->error, server);
        }
    } else {
        r->ok = true;
    }
    mail_proc_result_free(&p);
}

/** @brief Runs `steps`, then copies the error out on failure; `*r` is the caller's to free. */
static bool run_steps(const MailLogin *s, const MailImapStep *steps, size_t n, Str *error, const MailCancel *cancel,
                      MailImapResult *r) {
    memset(r, 0, sizeof(*r));
    mail_run_imap(s, steps, n, true, cancel, 120000, r);
    if (!r->ok && error) str_set(error, sv_of(&r->error));
    return r->ok;
}

static MailImapStep step(StrView mailbox, StrView request) {
    MailImapStep st = {mailbox, request, sv_make("", 0)};
    return st;
}

bool mail_list_folders(const MailLogin *s, MailFolderList *out, Str *error, const MailCancel *cancel) {
    const MailImapStep st = step(sv_make("", 0), SV_LIT("LIST \"\" \"*\""));
    MailImapResult r;
    const bool ok = run_steps(s, &st, 1, error, cancel, &r);
    if (ok) {
        mail_folder_list_free(out);
        mail_read_list_responses(&r.responses, out);
    }
    mail_imap_result_free(&r);
    return ok;
}

bool mail_select_mailbox(const MailLogin *s, StrView mailbox, MailSelectInfo *out, Str *error,
                         const MailCancel *cancel) {
    const MailImapStep st = step(mailbox, SV_LIT("NOOP"));
    MailImapResult r;
    const bool ok = run_steps(s, &st, 1, error, cancel, &r);
    if (ok) *out = mail_read_select(&r.responses);
    mail_imap_result_free(&r);
    return ok;
}

bool mail_list_folders_and_select(const MailLogin *s, StrView mailbox, MailFolderList *folders, MailSelectInfo *sel,
                                  Str *error, const MailCancel *cancel) {
    const MailImapStep st[2] = {step(sv_make("", 0), SV_LIT("LIST \"\" \"*\"")), step(mailbox, SV_LIT("NOOP"))};
    MailImapResult r;
    const bool ok = run_steps(s, st, 2, error, cancel, &r);
    if (ok) {
        mail_folder_list_free(folders);
        mail_read_list_responses(&r.responses, folders);
        *sel = mail_read_select(&r.responses);
    }
    mail_imap_result_free(&r);
    return ok;
}

bool mail_fetch_summaries(const MailLogin *s, StrView mailbox, StrView set, bool by_uid, MailSummaryList *out,
                          Str *error, const MailCancel *cancel, MailSelectInfo *sel) {
    Str cmd = str_from_cstr(by_uid ? "UID FETCH " : "FETCH ");
    str_append(&cmd, set);
    str_push(&cmd, ' ');
    str_append_cstr(&cmd, mail_summary_fetch_items());
    const MailImapStep st = step(mailbox, sv_of(&cmd));
    MailImapResult r;
    const bool ok = run_steps(s, &st, 1, error, cancel, &r);
    if (sel) *sel = mail_read_select(&r.responses);
    if (ok) {
        mail_summary_list_free(out);
        mail_read_fetch_summaries(&r.responses, out);
    }
    mail_imap_result_free(&r);
    str_free(&cmd);
    return ok;
}

bool mail_peek_messages(const MailLogin *s, StrView mailbox, const uint32_t *uids, size_t n, MailUidBodyList *out,
                        Str *error, const MailCancel *cancel) {
    if (n == 0) return true;
    Str set = mail_imap_set(uids, n);
    Str cmd = str_from_cstr("UID FETCH ");
    str_append(&cmd, sv_of(&set));
    str_append_cstr(&cmd, " (UID BODY.PEEK[])");
    const MailImapStep st = step(mailbox, sv_of(&cmd));
    MailImapResult r;
    const bool ok = run_steps(s, &st, 1, error, cancel, &r);
    if (ok) {
        mail_uid_body_list_free(out);
        mail_read_fetch_bodies(&r.responses, out);
    }
    mail_imap_result_free(&r);
    str_free(&cmd);
    str_free(&set);
    return ok;
}

bool mail_fetch_message(const MailLogin *s, StrView mailbox, uint32_t uid, Str *raw, Str *error,
                        const MailCancel *cancel) {
    Str suffix = str_printf(";UID=%u", (unsigned)uid);
    const MailImapStep st = {mailbox, sv_make("", 0), sv_of(&suffix)};
    MailImapResult r;
    memset(&r, 0, sizeof(r));
    mail_run_imap(s, &st, 1, false, cancel, 120000, &r);
    const bool ok = r.ok;
    if (!ok) {
        if (error) str_set(error, sv_of(&r.error));
    } else {
        str_move(raw, &r.body);
    }
    mail_imap_result_free(&r);
    str_free(&suffix);
    return ok;
}

bool mail_store_flags(const MailLogin *s, StrView mailbox, const uint32_t *uids, size_t n, StrView op, StrView flags,
                      Str *error, const MailCancel *cancel) {
    if (n == 0) return true;
    Str set = mail_imap_set(uids, n);
    Str cmd = str_from_cstr("UID STORE ");
    str_append(&cmd, sv_of(&set));
    str_push(&cmd, ' ');
    str_append(&cmd, op);
    str_push(&cmd, ' ');
    str_append(&cmd, flags);
    const MailImapStep st = step(mailbox, sv_of(&cmd));
    MailImapResult r;
    const bool ok = run_steps(s, &st, 1, error, cancel, &r);
    mail_imap_result_free(&r);
    str_free(&cmd);
    str_free(&set);
    return ok;
}

bool mail_move_messages(const MailLogin *s, StrView mailbox, const uint32_t *uids, size_t n, StrView dest,
                        Str *error, const MailCancel *cancel) {
    if (n == 0) return true;
    Str set = mail_imap_set(uids, n);
    Str qdest = mail_imap_quote(dest);
    Str move = str_printf("UID MOVE %s %s", str_cstr(&set), str_cstr(&qdest));
    MailImapStep st = step(mailbox, sv_of(&move));
    MailImapResult r;
    memset(&r, 0, sizeof(r));
    mail_run_imap(s, &st, 1, true, cancel, 120000, &r);
    bool ok = r.ok;
    if (!ok) {
        // A NO (no such folder, quota...) is the answer; only a server that
        // does not know MOVE at all (BAD) gets the COPY fallback.
        Str status = mail_tagged_status(&r.trace, &r.responses, SV_LIT("UID MOVE"));
        const bool is_no = starts_with_c(sv_of(&status), "NO");
        if (sv_eq_cstr(sv_of(&r.error), "cancelled") || status.len == 0 || is_no) {
            if (error) {
                if (is_no) {
                    str_set_cstr(error, "the server refused the move: ");
                    str_append(error, sv_trim(sv_tail(sv_of(&status), 2)));
                } else {
                    str_set(error, sv_of(&r.error));
                }
            }
        } else {
            // No MOVE (RFC 6851): copy, mark deleted, expunge just those.
            Str copy = str_printf("UID COPY %s %s", str_cstr(&set), str_cstr(&qdest));
            Str del = str_printf("UID STORE %s +FLAGS.SILENT (\\Deleted)", str_cstr(&set));
            const MailImapStep cs[2] = {step(mailbox, sv_of(&copy)), step(mailbox, sv_of(&del))};
            MailImapResult c;
            memset(&c, 0, sizeof(c));
            mail_run_imap(s, cs, 2, true, cancel, 120000, &c);
            if (!c.ok) {
                if (error) str_set(error, sv_of(&c.error));
            } else {
                Str expunge = str_printf("UID EXPUNGE %s", str_cstr(&set));
                st = step(mailbox, sv_of(&expunge));
                MailImapResult e;
                memset(&e, 0, sizeof(e));
                mail_run_imap(s, &st, 1, true, cancel, 120000, &e);
                if (!e.ok) {
                    mail_imap_result_free(&e);
                    memset(&e, 0, sizeof(e));
                    st = step(mailbox, SV_LIT("EXPUNGE"));
                    mail_run_imap(s, &st, 1, true, cancel, 120000, &e);
                }
                ok = e.ok;
                if (!ok && error) str_set(error, sv_of(&e.error));
                mail_imap_result_free(&e);
                str_free(&expunge);
            }
            mail_imap_result_free(&c);
            str_free(&copy);
            str_free(&del);
        }
        str_free(&status);
    }
    mail_imap_result_free(&r);
    str_free(&move);
    str_free(&qdest);
    str_free(&set);
    return ok;
}

bool mail_search_mailbox(const MailLogin *s, StrView mailbox, StrView query, MailU32List *uids, Str *error,
                         const MailCancel *cancel) {
    bool ascii = true;
    for (size_t k = 0; k < query.len; k++) ascii = ascii && (unsigned char)query.ptr[k] < 0x80;
    Str q = mail_imap_quote(query);
    Str cmd = STR_INIT;
    if (sv_eq_cstr(sv_of(&s->account.provider), "gmail") || sv_eq_cstr(sv_of(&s->account.imap_host), "imap.gmail.com")) {
        str_set_cstr(&cmd, "UID SEARCH X-GM-RAW ");
    } else {
        str_set_cstr(&cmd, "UID SEARCH ");
        if (!ascii) str_append_cstr(&cmd, "CHARSET UTF-8 ");
        str_append_cstr(&cmd, "TEXT ");
    }
    str_append(&cmd, sv_of(&q));
    const MailImapStep st = step(mailbox, sv_of(&cmd));
    MailImapResult r;
    const bool ok = run_steps(s, &st, 1, error, cancel, &r);
    if (ok) {
        array_free(uids);
        mail_read_search(&r.responses, uids);
    }
    mail_imap_result_free(&r);
    str_free(&cmd);
    str_free(&q);
    return ok;
}

static bool curl_upload(Str *config, int timeout_ms, const MailCancel *cancel, MailProcResult *p) {
    str_append_cstr(config, "connect-timeout = 20\n");
    const char *argv[] = {curl_program(), "-sS", "-K", "-", NULL};
    run_argv(argv, sv_of(config), timeout_ms, cancel, p);
    mail_wipe(config);
    str_free(config);
    return p->spawned;
}

bool mail_send(const MailLogin *s, StrView from_email, const StrView *recipients, size_t n, StrView message,
               Str *error, const MailCancel *cancel) {
    if (n == 0) {
        set_error(error, "no recipients");
        return false;
    }
    if (plaintext_refused(&s->account, sv_of(&s->account.smtp_host), error)) return false;
    Str path = write_temp_file(message, error);
    if (path.len == 0) return false;
    Str url = mail_smtp_url(&s->account);
    Str config = STR_INIT;
    auth_config(&config, s);
    tls_config(&config, &s->account, sv_of(&url));
    config_line(&config, "url", sv_of(&url));
    config_line(&config, "mail-from", from_email);
    for (size_t i = 0; i < n; i++) config_line(&config, "mail-rcpt", recipients[i]);
    config_line(&config, "upload-file", sv_of(&path));
    MailProcResult p;
    mail_proc_result_init(&p);
    curl_upload(&config, 300000, cancel, &p);
    remove(str_cstr(&path));
    bool ok = false;
    if (!p.spawned) {
        set_error(error, "could not run curl (is it installed?)");
    } else if (p.cancelled) {
        set_error(error, "cancelled");
    } else if (p.timed_out) {
        set_error(error, "the mail server timed out while sending");
    } else if (p.exit_code != 0) {
        if (error) {
            MailAccount smtp_view = s->account;  // shallow: only imap_host differs, for the message
            smtp_view.imap_host = s->account.smtp_host;
            Str why = mail_describe_curl_failure(p.exit_code, sv_of(&p.err), &smtp_view);
            str_move(error, &why);
            if (p.exit_code == 55 || p.exit_code == 26 || p.exit_code == 25) {
                str_set_cstr(error, "the server refused the message: ");
                str_append(error, sv_trim(sv_of(&p.err)));
            }
        }
    } else {
        ok = true;
    }
    mail_proc_result_free(&p);
    str_free(&url);
    str_free(&path);
    return ok;
}

bool mail_append_message(const MailLogin *s, StrView mailbox, StrView message, Str *error, const MailCancel *cancel) {
    if (plaintext_refused(&s->account, sv_of(&s->account.imap_host), error)) return false;
    Str path = write_temp_file(message, error);
    if (path.len == 0) return false;
    Str url = mail_imap_url(&s->account, mailbox);
    Str config = STR_INIT;
    auth_config(&config, s);
    tls_config(&config, &s->account, sv_of(&url));
    config_line(&config, "url", sv_of(&url));
    config_line(&config, "upload-file", sv_of(&path));
    MailProcResult p;
    mail_proc_result_init(&p);
    curl_upload(&config, 300000, cancel, &p);
    remove(str_cstr(&path));
    const bool ok = p.spawned && p.exit_code == 0;
    if (!ok && error) {
        if (p.spawned) {
            Str why = mail_describe_curl_failure(p.exit_code, sv_of(&p.err), &s->account);
            str_move(error, &why);
        } else {
            str_set_cstr(error, "could not run curl");
        }
    }
    mail_proc_result_free(&p);
    str_free(&url);
    str_free(&path);
    return ok;
}

// --- OAuth2 browser sign-in -------------------------------------------------

#if defined(_WIN32)
typedef int SockLen;
static void close_sock(long long fd) { closesocket((SOCKET)fd); }
static void wsa_start(void) {
    WSADATA w;
    WSAStartup(MAKEWORD(2, 2), &w);
}
static bool sockets_ready(void) {
    static Once once = ONCE_INIT;
    once_run(&once, wsa_start);
    return true;
}
#else
typedef socklen_t SockLen;
static void close_sock(long long fd) { close((int)fd); }
static bool sockets_ready(void) { return true; }
#endif

// Waits up to `ms` for `fd` to be readable.
static bool wait_readable(long long fd, int ms) {
#if defined(_WIN32)
    WSAPOLLFD p;
    memset(&p, 0, sizeof(p));
    p.fd = (SOCKET)fd;
    p.events = POLLRDNORM;
    return WSAPoll(&p, 1, ms) > 0;
#else
    struct pollfd p = {(int)fd, POLLIN, 0};
    return poll(&p, 1, ms) > 0;
#endif
}

static void send_all(long long fd, StrView data) {
    size_t off = 0;
    while (off < data.len) {
#if defined(_WIN32)
        const int n = send((SOCKET)fd, data.ptr + off, (int)(data.len - off), 0);
#elif defined(__APPLE__)
        const ssize_t n = send((int)fd, data.ptr + off, data.len - off, 0);
#else
        const ssize_t n = send((int)fd, data.ptr + off, data.len - off, MSG_NOSIGNAL);
#endif
        if (n <= 0) return;
        off += (size_t)n;
    }
}

static void send_browser_page(long long fd, const char *title, const char *text) {
    Str body = str_from_cstr("<!doctype html><meta charset=utf-8><title>mep mail</title>"
                             "<body style=\"font-family:system-ui,sans-serif;max-width:32em;margin:4em auto;"
                             "line-height:1.5\"><h2>");
    str_append_cstr(&body, title);
    str_append_cstr(&body, "</h2><p>");
    str_append_cstr(&body, text);
    str_append_cstr(&body, "</p></body>");
    Str resp = str_printf("HTTP/1.1 200 OK\r\nContent-Type: text/html; charset=utf-8\r\nContent-Length: %zu\r\n"
                          "Connection: close\r\n\r\n",
                          body.len);
    str_append(&resp, sv_of(&body));
    send_all(fd, sv_of(&resp));
    str_free(&resp);
    str_free(&body);
}

typedef struct CachedToken {
    Str token;
    long long expires_at;  // unix seconds
} CachedToken;

static StrMap g_tokens;  // "email|provider" -> CachedToken
static bool g_tokens_ready = false;

static void tokens_ready(void) {
    if (g_tokens_ready) return;
    strmap_init(&g_tokens, sizeof(CachedToken));
    g_tokens_ready = true;
}

static Str token_key(const MailAccount *a) {
    Str k = mail_lower(sv_of(&a->email));
    str_push(&k, '|');
    str_append(&k, sv_of(&a->oauth_provider));
    return k;
}

static void cache_token(const MailAccount *a, StrView token, long long expires_at) {
    lock(&g_token_mutex);
    tokens_ready();
    Str key = token_key(a);
    CachedToken *slot = strmap_put(&g_tokens, sv_of(&key), NULL);
    mail_wipe(&slot->token);
    str_set(&slot->token, token);
    slot->expires_at = expires_at;
    str_free(&key);
    mutex_unlock(&g_token_mutex);
}

typedef struct FormField {
    const char *name;
    StrView value;
} FormField;

static void post_token(const MailOAuthProvider *p, const FormField *fields, size_t n, const MailCancel *cancel,
                       MailOAuthTokens *t) {
    if (!mail_is_safe_auth_url(sv_of(&p->token_url))) {
        str_set_cstr(&t->error, "the token address must be https:// (");
        str_append(&t->error, sv_of(&p->token_url));
        str_push(&t->error, ')');
        return;
    }
    // Form fields (the code, the refresh token) go through the config on
    // stdin like every other secret; curl url-encodes them.
    Str config = STR_INIT;
    config_line(&config, "url", sv_of(&p->token_url));
    for (size_t i = 0; i < n; i++) {
        Str kv = str_from_cstr(fields[i].name);
        str_push(&kv, '=');
        str_append(&kv, fields[i].value);
        config_line(&config, "data-urlencode", sv_of(&kv));
        mail_wipe(&kv);
        str_free(&kv);
    }
    str_append_cstr(&config, "connect-timeout = 20\n");
    const char *argv[] = {curl_program(), "-sS", "-K", "-", NULL};
    MailProcResult r;
    mail_proc_result_init(&r);
    run_argv(argv, sv_of(&config), 60000, cancel, &r);
    mail_wipe(&config);
    str_free(&config);
    if (!r.spawned) {
        str_set_cstr(&t->error, "could not run curl (is it installed?)");
    } else if (r.cancelled) {
        str_set_cstr(&t->error, "cancelled");
    } else if (r.exit_code != 0) {
        str_free(&t->error);
        t->error = str_printf("the sign-in server could not be reached (curl exit %d)", r.exit_code);
    } else {
        mail_parse_token_response(sv_of(&r.out), t);
    }
    mail_wipe(&r.out);
    mail_proc_result_free(&r);
}

#if !defined(_WIN32) && !defined(__EMSCRIPTEN__)
static void reap_child(void *ctx) {
    const pid_t pid = *(pid_t *)ctx;
    free(ctx);
    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
    }
}
#endif

// Starts `argv` and lets it run on its own: no pipes, nothing waited for.
// A browser may stay up for the rest of the session (a fresh `firefox`),
// so it must never be tied to -- or killed with -- the sign-in job.
static bool spawn_detached(const StrView *argv, size_t argc) {
#if defined(__EMSCRIPTEN__)
    (void)argv;
    (void)argc;
    return false;
#elif defined(_WIN32)
    wchar_t *cmd = command_line(argv, argc);
    STARTUPINFOW si;
    memset(&si, 0, sizeof(si));
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi;
    memset(&pi, 0, sizeof(pi));
    const BOOL ok = CreateProcessW(NULL, cmd, NULL, NULL, FALSE, CREATE_NO_WINDOW | DETACHED_PROCESS, NULL, NULL, &si, &pi);
    free(cmd);
    if (!ok) return false;
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
#else
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_addopen(&fa, 1, "/dev/null", O_WRONLY, 0);
    posix_spawn_file_actions_addopen(&fa, 2, "/dev/null", O_WRONLY, 0);
    posix_spawnattr_t attr;
    posix_spawnattr_init(&attr);
    short flags = POSIX_SPAWN_SETPGROUP;  // its own process group: no signals of mep's reach it
#if defined(__APPLE__)
    flags |= POSIX_SPAWN_CLOEXEC_DEFAULT;
#endif
    posix_spawnattr_setflags(&attr, flags);
    posix_spawnattr_setpgroup(&attr, 0);
    char **args = c_argv(argv, argc);
    pid_t pid = -1;
    const int rc = posix_spawnp(&pid, args[0], &fa, &attr, args, environ);
    free_argv(args);
    posix_spawn_file_actions_destroy(&fa);
    posix_spawnattr_destroy(&attr);
    if (rc != 0) return false;
    // Reaped in the background whenever it exits, so it never lingers as a zombie.
    pid_t *ctx = xmalloc(sizeof(pid_t));
    *ctx = pid;
    Thread t;
    memset(&t, 0, sizeof(t));
    if (thread_start(&t, reap_child, ctx)) thread_detach(&t);
    else free(ctx);
    return true;
#endif
}

bool mail_open_in_browser(StrView url, Str *error) {
    StrView argv[3];
    size_t argc;
    Str cmd = STR_INIT;
    const char *browser = getenv("BROWSER");
    if (browser && *browser) {
        // $BROWSER may hold several ':'-separated commands; the first is used.
        str_set_cstr(&cmd, browser);
#if !defined(_WIN32)
        const size_t colon = sv_find_char(sv_of(&cmd), ':', 0);
        if (colon != NPOS) str_truncate(&cmd, colon);
#endif
        argv[0] = sv_of(&cmd);
        argv[1] = url;
        argc = 2;
    } else {
#if defined(__APPLE__)
        argv[0] = SV_LIT("open");
        argv[1] = url;
        argc = 2;
#elif defined(_WIN32)
        argv[0] = SV_LIT("rundll32.exe");
        argv[1] = SV_LIT("url.dll,FileProtocolHandler");
        argv[2] = url;
        argc = 3;
#else
        argv[0] = SV_LIT("xdg-open");
        argv[1] = url;
        argc = 2;
#endif
    }
    const bool ok = spawn_detached(argv, argc);
    if (!ok && error) {
        str_set_cstr(error, "could not start ");
        str_append(error, argv[0]);
    }
    str_free(&cmd);
    return ok;
}

void mail_oauth_listener_init(MailOAuthListener *l) {
    l->fd = -1;
    l->port = 0;
}

void mail_oauth_listener_close(MailOAuthListener *l) {
    if (l->fd >= 0) close_sock(l->fd);
    l->fd = -1;
}

bool mail_oauth_listener_listen(MailOAuthListener *l, Str *error) {
    if (!sockets_ready()) {
        set_error(error, "networking is unavailable");
        return false;
    }
#if defined(_WIN32)
    const SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) {
        set_error(error, "cannot open a socket");
        return false;
    }
    l->fd = (long long)s;
#else
    const int s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0) {
        set_error(error, "cannot open a socket");
        return false;
    }
    fcntl(s, F_SETFD, FD_CLOEXEC);
    l->fd = s;
#endif
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);  // never reachable from other machines
    addr.sin_port = 0;
    if (bind(s, (struct sockaddr *)&addr, sizeof(addr)) != 0 || listen(s, 8) != 0) {
        set_error(error, "cannot listen on 127.0.0.1");
        return false;
    }
    SockLen len = sizeof(addr);
    getsockname(s, (struct sockaddr *)&addr, &len);
    l->port = ntohs(addr.sin_port);
    return true;
}

Str mail_oauth_listener_await_code(MailOAuthListener *l, StrView state, int timeout_ms, const MailCancel *cancel,
                                   Str *error) {
    const int64_t start = now_ms();
    for (;;) {
        const int64_t ms = now_ms() - start;
        if (mail_cancel_requested(cancel)) {
            set_error(error, "cancelled");
            return str_from_cstr("");
        }
        if (ms > timeout_ms) {
            set_error(error, "no answer from the browser sign-in (timed out)");
            return str_from_cstr("");
        }
        if (!wait_readable(l->fd, 200)) continue;
#if defined(_WIN32)
        const SOCKET cs = accept((SOCKET)l->fd, NULL, NULL);
        if (cs == INVALID_SOCKET) continue;
        const long long c = (long long)cs;
#else
        const int ci = accept((int)l->fd, NULL, NULL);
        if (ci < 0) continue;
        const long long c = ci;
#if defined(__APPLE__)
        int one = 1;
        setsockopt(ci, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif
#endif
        // Read the request head (a browser sends it at once; give it 5s).
        Str req = STR_INIT;
        char buf[4096];
        while (sv_find(sv_of(&req), SV_LIT("\r\n\r\n"), 0) == NPOS && req.len < 65536 && wait_readable(c, 5000)) {
#if defined(_WIN32)
            const int n = recv((SOCKET)c, buf, (int)sizeof(buf), 0);
#else
            const ssize_t n = recv((int)c, buf, sizeof(buf), 0);
#endif
            if (n <= 0) break;
            str_append_n(&req, buf, (size_t)n);
        }
        // "GET /?code=...&state=... HTTP/1.1"
        StrView target = sv_make("", 0);
        if (starts_with_c(sv_of(&req), "GET ")) {
            const size_t sp = sv_find_char(sv_of(&req), ' ', 4);
            target = sp == NPOS ? sv_tail(sv_of(&req), 4) : sv_make(req.ptr + 4, sp - 4);
        }
        const size_t qm = sv_find_char(target, '?', 0);
        MailQueryList query = {NULL, 0, 0};
        mail_parse_query(qm == NPOS ? sv_make("", 0) : sv_tail(target, qm + 1), &query);
        StrView code = sv_make("", 0), got_state = sv_make("", 0), err = sv_make("", 0), err_desc = sv_make("", 0);
        for (size_t i = 0; i < query.len; i++) {
            const StrView k = sv_of(&query.items[i].key), v = sv_of(&query.items[i].value);
            if (sv_eq_cstr(k, "code")) code = v;
            else if (sv_eq_cstr(k, "state")) got_state = v;
            else if (sv_eq_cstr(k, "error")) err = v;
            else if (sv_eq_cstr(k, "error_description")) err_desc = v;
        }
        Str result = STR_INIT;
        bool done = false;
        if (code.len == 0 && err.len == 0) {
            // favicon.ico and the like
            send_all(c, SV_LIT("HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n"));
        } else if (!sv_eq(got_state, state)) {
            // Not the request this sign-in started (a stale tab, or someone else's page).
            send_browser_page(c, "Sign-in not recognised",
                              "This sign-in was not started by mep just now. Go back to mep and try again.");
        } else if (err.len) {
            send_browser_page(c, "Sign-in cancelled", "mep was not given access. You can close this tab.");
            if (error) {
                if (sv_eq_cstr(err, "access_denied")) {
                    str_set_cstr(error, "sign-in was cancelled in the browser");
                } else {
                    str_set(error, err);
                    if (err_desc.len) {
                        str_append_cstr(error, ": ");
                        str_append(error, err_desc);
                    }
                }
            }
            done = true;
        } else {
            send_browser_page(c, "Signed in",
                              "mep can now read and send your mail. You can close this tab and go back to mep.");
            str_set(&result, code);
            done = true;
        }
        close_sock(c);
        mail_query_list_free(&query);
        str_free(&req);
        if (done) return result;
    }
}

void mail_oauth_exchange_code(const MailOAuthProvider *p, const MailAccount *a, StrView code, StrView verifier,
                              StrView redirect_uri, const MailCancel *cancel, MailOAuthTokens *t) {
    FormField fields[6] = {{"grant_type", SV_LIT("authorization_code")},
                           {"code", code},
                           {"code_verifier", verifier},
                           {"redirect_uri", redirect_uri},
                           {"client_id", sv_of(&a->oauth_client_id)},
                           {"client_secret", sv_of(&a->oauth_client_secret)}};
    post_token(p, fields, a->oauth_client_secret.len ? 6 : 5, cancel, t);
    if (t->error.len == 0 && t->refresh_token.len == 0) {
        str_set_cstr(&t->error, "the provider gave no refresh token (sign in again, and allow offline access)");
    }
    if (t->error.len == 0) cache_token(a, sv_of(&t->access_token), (long long)time(NULL) + t->expires_in);
}

void mail_oauth_refresh(const MailOAuthProvider *p, const MailAccount *a, StrView refresh_token,
                        const MailCancel *cancel, MailOAuthTokens *t) {
    FormField fields[5];
    size_t n = 0;
    fields[n++] = (FormField){"grant_type", SV_LIT("refresh_token")};
    fields[n++] = (FormField){"refresh_token", refresh_token};
    fields[n++] = (FormField){"client_id", sv_of(&a->oauth_client_id)};
    if (a->oauth_client_secret.len) fields[n++] = (FormField){"client_secret", sv_of(&a->oauth_client_secret)};
    if (p->scope.len && sv_eq_cstr(sv_of(&p->id), "microsoft")) fields[n++] = (FormField){"scope", sv_of(&p->scope)};
    post_token(p, fields, n, cancel, t);
}

Str mail_login_secret(const MailAccount *acct, StrView stored, Str *new_stored, Str *error, const MailCancel *cancel) {
    if (acct->oauth_provider.len == 0) return str_from(stored);  // a password, or (oauth2) a token from secret_command
    MailAccount a;
    mail_account_init(&a);
    mail_account_copy(&a, acct);
    mail_fill_oauth_client(&a);  // the saved or built-in client, unless the account names one
    MailOAuthProvider p;
    memset(&p, 0, sizeof(p));
    Str out = STR_INIT;
    if (!mail_account_oauth_provider(&a, &p)) {
        if (error) {
            str_set_cstr(error, "unknown sign-in provider \"");
            str_append(error, sv_of(&a.oauth_provider));
            str_push(error, '"');
        }
        mail_account_free(&a);
        return out;
    }
    const long long now = (long long)time(NULL);
    bool cached = false;
    {
        lock(&g_token_mutex);
        tokens_ready();
        Str key = token_key(&a);
        const CachedToken *it = strmap_get(&g_tokens, sv_of(&key));
        if (it && it->expires_at - 120 > now) {
            str_set(&out, sv_of(&it->token));
            cached = true;
        }
        str_free(&key);
        mutex_unlock(&g_token_mutex);
    }
    if (!cached) {
        MailOAuthTokens t;
        memset(&t, 0, sizeof(t));
        mail_oauth_refresh(&p, &a, stored, cancel, &t);
        if (t.error.len) {
            if (error) {
                if (starts_with_c(sv_of(&t.error), "invalid_grant")) {
                    str_set_cstr(error, "the ");
                    str_append(error, sv_of(&p.label));
                    str_append_cstr(error, " sign-in has expired or was revoked -- run :MailSignIn to sign in again");
                    if (sv_eq_cstr(sv_of(&p.id), "google")) {
                        str_append_cstr(error, " (a Google client still in \"Testing\" expires sign-ins after 7 days; "
                                               "publishing it stops that)");
                    }
                } else {
                    str_set(error, sv_of(&p.label));
                    str_append_cstr(error, " sign-in failed: ");
                    str_append(error, sv_of(&t.error));
                }
            }
        } else {
            if (t.refresh_token.len && !sv_eq(sv_of(&t.refresh_token), stored)) {
                // Rotated (Microsoft does this on every refresh): keep the new one.
                // In the background: no dialog. If it cannot be saved, the new token
                // still serves this session (the editor caches *new_stored).
                mail_store_secret(&a, sv_of(&t.refresh_token), NULL, false);
                str_set(new_stored, sv_of(&t.refresh_token));
            }
            cache_token(&a, sv_of(&t.access_token), now + (t.expires_in > 0 ? t.expires_in : 3600));
            str_set(&out, sv_of(&t.access_token));
        }
        mail_wipe(&t.access_token);
        mail_wipe(&t.refresh_token);
        mail_oauth_tokens_free(&t);
    }
    mail_oauth_provider_free(&p);
    mail_account_free(&a);
    return out;
}

void mail_forget_access_token(const MailAccount *a) {
    lock(&g_token_mutex);
    tokens_ready();
    Str key = token_key(a);
    CachedToken old;
    if (strmap_remove(&g_tokens, sv_of(&key), &old)) {
        mail_wipe(&old.token);
        str_free(&old.token);
    }
    str_free(&key);
    mutex_unlock(&g_token_mutex);
}

void mail_forget_all_access_tokens(void) {
    lock(&g_token_mutex);
    tokens_ready();
    for (size_t i = 0; i < strmap_len(&g_tokens); i++) {
        CachedToken *t = strmap_value_at(&g_tokens, i);
        mail_wipe(&t->token);
        str_free(&t->token);
    }
    strmap_clear(&g_tokens);
    mutex_unlock(&g_token_mutex);
#if defined(__APPLE__)
    lock(&g_keychain_mutex);
    keychain_maps();
    for (size_t i = 0; i < strmap_len(&g_keychain_cache); i++) {
        Str *v = strmap_value_at(&g_keychain_cache, i);
        mail_wipe(v);
        str_free(v);
    }
    strmap_clear(&g_keychain_cache);
    mutex_unlock(&g_keychain_mutex);
#endif
}
