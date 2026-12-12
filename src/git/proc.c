// A small blocking subprocess runner for hooks and the git-CLI fallbacks
// (non-fast-forward merge, rebase, conflicting stash apply), used from a
// job worker thread -- never the UI thread.
//
// Native POSIX only: on Windows and in the web build (Emscripten has no
// processes) it reports "could not run" (-1), which every caller already
// handles.

// posix_spawn/poll/pipe under -std=c17; must precede every system header.
#if !defined(_WIN32) && !defined(__EMSCRIPTEN__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif

#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "git/git.h"

#if !defined(_WIN32) && !defined(__EMSCRIPTEN__)
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
extern char **environ;
#define GIT_HAVE_SPAWN 1
#endif

#if defined(GIT_HAVE_SPAWN)
typedef struct CStrs {
    char **items;
    size_t len, cap;
} CStrs;

static char *dup_sv(StrView v) {
    char *s = (char *)malloc(v.len + 1);
    if (v.len) memcpy(s, v.ptr, v.len);
    s[v.len] = '\0';
    return s;
}

static void cstrs_free(CStrs *l) {
    for (size_t i = 0; i < l->len; i++) free(l->items[i]);
    array_free(l);
}

static void close3(int a, int b, int c) {
    close(a);
    close(b);
    close(c);
}
#endif

int git_run_process(const StrView *argv, size_t argc, const char *cwd, const StrView *env, size_t n_env, Str *out,
                    Str *err, const StrView *stdin_data) {
#if !defined(GIT_HAVE_SPAWN)
    (void)argv;
    (void)argc;
    (void)cwd;
    (void)env;
    (void)n_env;
    (void)out;
    (void)err;
    (void)stdin_data;
    return -1;
#else
    if (argc == 0) return -1;
    int out_pipe[2], err_pipe[2], in_pipe[2];
    if (pipe(out_pipe) != 0) return -1;
    if (pipe(err_pipe) != 0) {
        close(out_pipe[0]);
        close(out_pipe[1]);
        return -1;
    }
    if (pipe(in_pipe) != 0) {
        close(out_pipe[0]);
        close(out_pipe[1]);
        close(err_pipe[0]);
        close(err_pipe[1]);
        return -1;
    }
    fcntl(out_pipe[0], F_SETFD, FD_CLOEXEC);
    fcntl(err_pipe[0], F_SETFD, FD_CLOEXEC);
    fcntl(in_pipe[1], F_SETFD, FD_CLOEXEC);
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_adddup2(&fa, in_pipe[0], 0);
    posix_spawn_file_actions_adddup2(&fa, out_pipe[1], 1);
    posix_spawn_file_actions_adddup2(&fa, err_pipe[1], 2);
    posix_spawn_file_actions_addclose(&fa, in_pipe[0]);
    posix_spawn_file_actions_addclose(&fa, out_pipe[1]);
    posix_spawn_file_actions_addclose(&fa, err_pipe[1]);
    // posix_spawn has no portable chdir action; run through a tiny shell
    // wrapper only for the directory change, exec'ing the real program.
    CStrs args = {NULL, 0, 0};
    if (cwd && *cwd) {
        static const char *const kWrap[] = {"/bin/sh", "-c", "cd \"$1\" && shift && exec \"$@\"", "sh"};
        for (size_t i = 0; i < 4; i++) {
            char *s = dup_sv(sv_from_cstr(kWrap[i]));
            array_push(&args, s);
        }
        char *c = dup_sv(sv_from_cstr(cwd));
        array_push(&args, c);
    }
    for (size_t i = 0; i < argc; i++) {
        char *s = dup_sv(argv[i]);
        array_push(&args, s);
    }
    {
        char *end = NULL;
        array_push(&args, end);
    }
    CStrs envs = {NULL, 0, 0};
    for (char **e = environ; *e; ++e) {
        const StrView s = sv_from_cstr(*e);
        bool overridden = false;
        for (size_t k = 0; k < n_env; k++) {
            const StrView name = env[2 * k];
            if (s.len > name.len && sv_starts_with(s, name) && s.ptr[name.len] == '=') overridden = true;
        }
        if (!overridden) {
            char *d = dup_sv(s);
            array_push(&envs, d);
        }
    }
    for (size_t k = 0; k < n_env; k++) {
        Str kv = str_from(env[2 * k]);
        str_push(&kv, '=');
        str_append(&kv, env[2 * k + 1]);
        char *d = dup_sv(str_view(&kv));
        str_free(&kv);
        array_push(&envs, d);
    }
    {
        char *end = NULL;
        array_push(&envs, end);
    }
    pid_t pid = 0;
    const int rc = posix_spawnp(&pid, args.items[0], &fa, NULL, args.items, envs.items);
    posix_spawn_file_actions_destroy(&fa);
    cstrs_free(&args);
    cstrs_free(&envs);
    close3(in_pipe[0], out_pipe[1], err_pipe[1]);
    if (rc != 0) {
        close3(in_pipe[1], out_pipe[0], err_pipe[0]);
        return -1;
    }
    if (stdin_data && stdin_data->len) {
        size_t done = 0;
        while (done < stdin_data->len) {
            const ssize_t n = write(in_pipe[1], stdin_data->ptr + done, stdin_data->len - done);
            if (n < 0) {
                if (errno == EINTR) continue;
                break;
            }
            done += (size_t)n;
        }
    }
    close(in_pipe[1]);
    struct pollfd fds[2] = {{out_pipe[0], POLLIN, 0}, {err_pipe[0], POLLIN, 0}};
    int open_fds = 2;
    char *buf = (char *)malloc(65536);
    while (open_fds > 0) {
        const int n = poll(fds, 2, -1);
        if (n < 0) {
            if (errno == EINTR) continue;
            break;
        }
        for (int i = 0; i < 2; i++) {
            if (fds[i].fd < 0 || !(fds[i].revents & (POLLIN | POLLHUP | POLLERR))) continue;
            const ssize_t r = read(fds[i].fd, buf, 65536);
            if (r <= 0) {
                close(fds[i].fd);
                fds[i].fd = -1;
                open_fds--;
                continue;
            }
            Str *dst = i == 0 ? out : err;
            if (dst) str_append_n(dst, buf, (size_t)r);
        }
    }
    free(buf);
    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
    }
    if (WIFEXITED(status)) {
        const int code = WEXITSTATUS(status);
        // 126/127 from the cd-wrapper's exec means the program couldn't run.
        if (code == 126 || code == 127) return -1;
        return code;
    }
    return 128 + (WIFSIGNALED(status) ? WTERMSIG(status) : 0);
#endif
}
