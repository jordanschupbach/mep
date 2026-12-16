#include "indexed_lsp_text.h"
#ifndef _WIN32
#include <errno.h>
#include <unistd.h>
#include <sys/wait.h>

// Pass the compiler its arguments directly, including paths with quotes.
int indexed_redirect(const char *dir, char *const argv[], Str *result, int input, int errors) {
    int fd[2];
    if (pipe(fd)) return -1;
    pid_t pid = fork();
    if (pid == 0) {
        close(fd[0]);
        if ((dir && chdir(dir)) || dup2(fd[1], STDOUT_FILENO) < 0 ||
            dup2(errors < 0 ? fd[1] : errors, STDERR_FILENO) < 0 || (input >= 0 && dup2(input, STDIN_FILENO) < 0))
            _exit(127);
        close(fd[1]);
        if (input > 2) close(input);
        if (errors > 2) close(errors);
        execvp(argv[0], argv);
        _exit(127);
    }
    close(fd[1]);
    if (pid < 0) {
        close(fd[0]);
        return -1;
    }
    char buf[4096];
    for (;;) {
        ssize_t n = read(fd[0], buf, sizeof(buf));
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        str_append_n(result, buf, (size_t)n);
    }
    close(fd[0]);
    int status;
    while (waitpid(pid, &status, 0) < 0)
        if (errno != EINTR) return -1;
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}
int indexed_capture(const char *dir, char *const argv[], Str *result) {
    return indexed_redirect(dir, argv, result, -1, -1);
}
#endif
