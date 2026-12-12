#if !defined(_WIN32) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE  // pipe/fcntl under -std=c17
#endif

#include "frame_activity.h"

#include "base/thread.h"

#if !defined(_WIN32) && !defined(__EMSCRIPTEN__)
#include <fcntl.h>
#include <unistd.h>
#define MEP_WAKE_PIPE 1
#endif

static AtomicInt g_epoch;

void activity_note(void) { atomic_int_add(&g_epoch, 1); }

unsigned long activity_epoch(void) { return (unsigned long)atomic_int_load(&g_epoch); }

#if MEP_WAKE_PIPE

static int g_fds[2] = {-1, -1};
static Once g_pipe_once = ONCE_INIT;

static void open_pipe(void) {
    int fds[2];
    if (pipe(fds) != 0) return;
    for (int i = 0; i < 2; i++) {
        fcntl(fds[i], F_SETFL, fcntl(fds[i], F_GETFL) | O_NONBLOCK);
        fcntl(fds[i], F_SETFD, FD_CLOEXEC);
    }
    g_fds[0] = fds[0];
    g_fds[1] = fds[1];
}

static const int *pipe_fds(void) {
    once_run(&g_pipe_once, open_pipe);
    return g_fds;
}

int activity_wake_fd(void) { return pipe_fds()[0]; }

void activity_wake_main_loop(void) {
    const int fd = pipe_fds()[1];
    if (fd < 0) return;
    const char byte = 1;
    ssize_t n = write(fd, &byte, 1);  // (full: the loop is already due to wake)
    (void)n;
}

void activity_drain_wakes(void) {
    const int fd = activity_wake_fd();
    if (fd < 0) return;
    char buf[256];
    while (read(fd, buf, sizeof buf) > 0) {
    }
}

#else

int activity_wake_fd(void) { return -1; }
void activity_wake_main_loop(void) {}
void activity_drain_wakes(void) {}

#endif
