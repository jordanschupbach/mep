#include "r_lsp_help.h"

#include "base/fs.h"
#include "base/array.h"
#include "embed/lsp/r_help.R.h"

#include <stdlib.h>

#ifdef _WIN32
#include <windows.h>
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

enum { HELP_TIMEOUT_MS = 5000, MAX_HELP_BYTES = 1024 * 1024 };

static Str project_renviron(StrView directory) {
    if (!directory.len) return (Str){0};
    Str absolute = {0};
    if (!path_is_absolute(directory)) {
        Str current = {0};
        if (!fs_cwd(&current)) return (Str){0};
        absolute = path_join(str_view(&current), directory);
        str_free(&current);
        directory = str_view(&absolute);
    }

    Str result = {0};
    while (directory.len) {
        result = path_join(directory, SV_LIT(".Renviron"));
        if (fs_is_file(str_cstr(&result))) break;
        str_free(&result);
        StrView parent, file;
        path_split_parent(directory, &parent, &file);
        if (sv_eq(parent, directory)) break;
        directory = parent;
    }
    str_free(&absolute);
    return result;
}

#ifdef _WIN32
static void append_slashes(Str *command, size_t count) {
    while (count--) str_push(command, '\\');
}

// CreateProcess receives argv encoding directly, without a shell.
static void quote_argument(Str *command, StrView argument) {
    if (command->len) str_push(command, ' ');
    str_push(command, '"');
    size_t slashes = 0;
    for (size_t i = 0; i < argument.len; ++i) {
        char ch = argument.ptr[i];
        if (ch == '\\') {
            ++slashes;
            continue;
        }
        append_slashes(command, ch == '"' ? slashes * 2 + 1 : slashes);
        slashes = 0;
        str_push(command, ch);
    }
    append_slashes(command, slashes * 2);
    str_push(command, '"');
}

static Str run_help(const StrList *args, const Str *directory, const Str *renviron) {
    Str output = {0};
    ULONGLONG deadline = GetTickCount64() + HELP_TIMEOUT_MS;
    SECURITY_ATTRIBUTES security = {sizeof(security), NULL, TRUE};
    HANDLE reader, writer;
    if (!CreatePipe(&reader, &writer, &security, 0)) return output;
    SetHandleInformation(reader, HANDLE_FLAG_INHERIT, 0);
    HANDLE null_device = CreateFileA("NUL", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                     &security, OPEN_EXISTING, 0, NULL);
    STARTUPINFOA startup = {0};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdInput = null_device;
    startup.hStdOutput = writer;
    startup.hStdError = null_device;
    PROCESS_INFORMATION process = {0};

    Str command = {0};
    for (size_t i = 0; i < args->len; ++i) quote_argument(&command, str_view(&args->items[i]));
    if (renviron->len) SetEnvironmentVariableA("R_ENVIRON_USER", str_cstr(renviron));
    BOOL started = CreateProcessA(NULL, command.ptr, NULL, NULL, TRUE, CREATE_NO_WINDOW,
                                  NULL, directory->len ? str_cstr(directory) : NULL, &startup, &process);
    if (renviron->len) SetEnvironmentVariableA("R_ENVIRON_USER", NULL);
    str_free(&command);
    CloseHandle(writer);
    if (null_device != INVALID_HANDLE_VALUE) CloseHandle(null_device);
    if (!started) {
        CloseHandle(reader);
        return output;
    }

    bool failed = false;
    for (;;) {
        if (GetTickCount64() >= deadline) {
            failed = true;
            break;
        }
        DWORD available = 0;
        if (!PeekNamedPipe(reader, NULL, 0, NULL, &available, NULL)) break;
        if (available) {
            char bytes[4096];
            DWORD read_count = 0, limit = available < sizeof(bytes) ? available : (DWORD)sizeof(bytes);
            if (!ReadFile(reader, bytes, limit, &read_count, NULL)) break;
            str_append_n(&output, bytes, read_count);
            if (output.len > MAX_HELP_BYTES) {
                failed = true;
                break;
            }
        } else if (WaitForSingleObject(process.hProcess, 10) == WAIT_OBJECT_0) {
            break;
        }
    }
    if (failed || WaitForSingleObject(process.hProcess, 0) != WAIT_OBJECT_0) {
        failed = true;
        TerminateProcess(process.hProcess, 1);
    }
    WaitForSingleObject(process.hProcess, 1000);
    DWORD status = 1;
    GetExitCodeProcess(process.hProcess, &status);
    CloseHandle(reader);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    if (failed || status != 0) str_free(&output);
    return output;
}
#else
static int64_t monotonic_ns(void) {
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (int64_t)now.tv_sec * INT64_C(1000000000) + now.tv_nsec;
}

static void run_child(const int fds[2], char *const *args, const Str *directory, const Str *renviron) {
    setpgid(0, 0);
    int null_device = open("/dev/null", O_RDWR);
    if (null_device >= 0) {
        dup2(null_device, STDIN_FILENO);
        dup2(null_device, STDERR_FILENO);
        if (null_device > STDERR_FILENO) close(null_device);
    }
    dup2(fds[1], STDOUT_FILENO);
    close(fds[0]);
    close(fds[1]);
    if (directory->len && chdir(str_cstr(directory)) != 0) _exit(127);
    if (renviron->len) setenv("R_ENVIRON_USER", str_cstr(renviron), 1);
    execvp(args[0], args);
    _exit(127);
}

static Str run_help(const StrList *args, const Str *directory, const Str *renviron) {
    Str output = {0};
    int64_t deadline = monotonic_ns() + (int64_t)HELP_TIMEOUT_MS * INT64_C(1000000);
    int fds[2];
    if (pipe(fds) != 0) return output;
    ARRAY(char *) argv = {0};
    for (size_t i = 0; i < args->len; ++i) array_push(&argv, args->items[i].ptr);
    array_push(&argv, NULL);
    pid_t child = fork();
    if (!child) run_child(fds, argv.items, directory, renviron);
    array_free(&argv);
    close(fds[1]);
    if (child < 0) {
        close(fds[0]);
        return output;
    }

    bool failed = false;
    for (;;) {
        int64_t left_ms = (deadline - monotonic_ns()) / INT64_C(1000000);
        if (left_ms <= 0) {
            failed = true;
            break;
        }
        struct pollfd fd = {fds[0], POLLIN, 0};
        int ready = poll(&fd, 1, (int)left_ms);
        if (ready < 0 && errno == EINTR) continue;
        if (ready <= 0) {
            failed = true;
            break;
        }
        char bytes[4096];
        ssize_t size = read(fds[0], bytes, sizeof(bytes));
        if (size < 0 && errno == EINTR) continue;
        if (size <= 0) break;
        str_append_n(&output, bytes, (size_t)size);
        if (output.len > MAX_HELP_BYTES) {
            failed = true;
            break;
        }
    }
    close(fds[0]);
    int status = 0;
    // A child can close stdout before exiting, so bound the wait too.
    while (!failed) {
        pid_t done = waitpid(child, &status, WNOHANG);
        if (done == child) {
            if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) str_free(&output);
            return output;
        }
        if (done < 0 && errno != EINTR) {
            str_free(&output);
            return output;
        }
        if (monotonic_ns() >= deadline) break;
        poll(NULL, 0, 10);
    }
    kill(-child, SIGKILL);
    kill(child, SIGKILL);
    while (waitpid(child, &status, 0) < 0 && errno == EINTR) {}
    str_free(&output);
    return output;
}
#endif

static Str lookup(const RLspHelpQuery *query, const Str *directory, const Str *renviron,
                  StrView topic, StrView mode) {
    const char *configured = getenv("MEP_RSCRIPT");
    StrList args = {0};
    strlist_push_cstr(&args, configured && *configured ? configured : "Rscript");
    strlist_push(&args, SV_LIT("--no-save"));
    strlist_push(&args, SV_LIT("--no-restore"));
    strlist_push(&args, SV_LIT("--no-site-file"));
    strlist_push(&args, SV_LIT("--no-init-file"));
    if (!renviron->len) strlist_push(&args, SV_LIT("--no-environ"));
    strlist_push(&args, SV_LIT("-e"));
    strlist_push_cstr(&args, kEmbed_lsp_r_help_R);
    strlist_push(&args, topic);
    strlist_push(&args, query->package);
    strlist_push(&args, mode);
    for (size_t i = 0; i < query->package_count; ++i) strlist_push(&args, query->packages[i]);

    // Empty arguments still need a NUL-terminated argv entry.
    for (size_t i = 0; i < args.len; ++i) str_reserve(&args.items[i], 1);
    Str text = run_help(&args, directory, renviron);
    strlist_free(&args);
    return text;
}

Str r_lsp_installed_help(const RLspHelpQuery *query, StrView directory) {
    if (!query->topic.len) return (Str){0};
    Str cwd = str_from(directory);
    Str renviron = project_renviron(directory);
    Str text = lookup(query, &cwd, &renviron, query->topic, query->member ? SV_LIT("member") : SV_LIT(""));
    if (query->member && !text.len) {
        str_free(&text);
        if (query->fallback_topic.len) {
            Str mode = str_from(SV_LIT("method:"));
            str_append(&mode, query->fallback_topic);
            text = lookup(query, &cwd, &renviron, query->topic, str_view(&mode));
            str_free(&mode);
            if (!text.len) {
                str_free(&text);
                text = lookup(query, &cwd, &renviron, query->fallback_topic, SV_LIT("member"));
            }
        } else {
            text = lookup(query, &cwd, &renviron, query->topic, SV_LIT("method"));
        }
    }
    str_free(&renviron);
    str_free(&cwd);
    return text;
}
