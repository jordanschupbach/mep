#include "python_lsp_interpreter.h"

#include "base/fs.h"

#include <stdio.h>
#include <stdlib.h>

#ifdef _WIN32
#include "base64.h"
#else
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#endif

static Str venv_python(StrView directory) {
#ifdef _WIN32
    Str path = path_join(directory, SV_LIT("Scripts/python.exe"));
#else
    Str path = path_join(directory, SV_LIT("bin/python"));
#endif
    if (!fs_is_file(str_cstr(&path))) str_free(&path);
    return path;
}

Str python_lsp_find_interpreter(StrView configured, StrView directory) {
    if (configured.len) return str_from(configured);
    const char *env = getenv("MEP_PYTHON");
    if (env && *env) return str_from_cstr(env);
    const char *venv = getenv("VIRTUAL_ENV");
    if (venv && *venv) {
        Str python = venv_python(sv_from_cstr(venv));
        if (python.len) return python;
    }

    for (int depth = 0; depth < 32 && directory.len; ++depth) {
        static const char *const names[] = {".venv", "venv"};
        for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); ++i) {
            Str path = path_join(directory, sv_from_cstr(names[i]));
            Str python = venv_python(str_view(&path));
            str_free(&path);
            if (python.len) return python;
        }
        StrView parent, filename;
        path_split_parent(directory, &parent, &filename);
        if (sv_eq(parent, directory)) break;
        directory = parent;
    }
#ifdef _WIN32
    return str_from_cstr("python");
#else
    return str_from_cstr("python3");
#endif
}

#ifdef _WIN32
Str python_lsp_run_introspection(const char *python, const char *script, const char *directory, const char *name) {
    Str encoded = {0}, command = {0}, result = {0};
    StrView body = sv_from_cstr(script);
    base64_encode(&encoded, (const unsigned char *)body.ptr, body.len);
    if (*directory) str_appendf(&command, "cd /d \"%s\" && ", directory);
    str_appendf(&command, "\"%s\" -c \"import base64;exec(base64.b64decode('%s'))\" %s 2>NUL",
                python, str_cstr(&encoded), name);
    str_free(&encoded);
    FILE *child = _popen(str_cstr(&command), "rb");
    str_free(&command);
    if (child) {
        char buffer[4096];
        size_t count;
        while ((count = fread(buffer, 1, sizeof(buffer), child)) > 0) str_append_n(&result, buffer, count);
        if (_pclose(child) != 0) str_free(&result);
    }
    return result;
}
#else
static int64_t monotonic_ns(void) {
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (int64_t)now.tv_sec * INT64_C(1000000000) + now.tv_nsec;
}

static void run_child(const int fds[2], const char *python, const char *script, const char *directory,
                      const char *name) {
    // A timeout can kill the interpreter and any children it spawned.
    setpgid(0, 0);
    int null_fd = open("/dev/null", O_RDWR);
    if (null_fd >= 0) {
        dup2(null_fd, STDIN_FILENO);
        dup2(null_fd, STDERR_FILENO);
        if (null_fd > STDERR_FILENO) close(null_fd);
    }
    dup2(fds[1], STDOUT_FILENO);
    close(fds[0]);
    close(fds[1]);
    if (*directory && chdir(directory) != 0) _exit(127);
    execlp(python, python, "-c", script, name, (char *)NULL);
    _exit(127);
}

Str python_lsp_run_introspection(const char *python, const char *script, const char *directory, const char *name) {
    Str result = {0};
    int fds[2];
    if (pipe(fds) != 0) return result;
    pid_t child = fork();
    if (!child) run_child(fds, python, script, directory, name);
    close(fds[1]);
    if (child < 0) {
        close(fds[0]);
        return result;
    }

    bool timed_out = false;
    int64_t deadline = monotonic_ns() + INT64_C(10000000000);
    for (;;) {
        int64_t left_ms = (deadline - monotonic_ns()) / INT64_C(1000000);
        if (left_ms <= 0) {
            timed_out = true;
            break;
        }
        struct pollfd pending = {fds[0], POLLIN, 0};
        int ready = poll(&pending, 1, (int)left_ms);
        if (ready < 0 && errno == EINTR) continue;
        if (ready <= 0) {
            timed_out = ready == 0;
            break;
        }
        char buffer[4096];
        ssize_t count = read(fds[0], buffer, sizeof(buffer));
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) break;
        str_append_n(&result, buffer, (size_t)count);
    }

    close(fds[0]);
    if (timed_out) kill(-child, SIGKILL);
    int status = 0;
    pid_t waited;
    do {
        waited = waitpid(child, &status, 0);
    } while (waited < 0 && errno == EINTR);
    if (timed_out || waited < 0 || !WIFEXITED(status) || WEXITSTATUS(status) != 0) str_free(&result);
    return result;
}
#endif
