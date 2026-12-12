// Must precede every system header: forkpty, pipe2, setenv, kill & co
// under -std=c17.
#if !defined(_WIN32) && !defined(__EMSCRIPTEN__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE
#endif

#include "job.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/mem.h"
#include "base/thread.h"
#include "frame_activity.h"

#if !defined(__EMSCRIPTEN__) && !defined(_WIN32)
#define MEP_JOB_POSIX 1
#include <fcntl.h>  // O_CLOEXEC, for request_stop's self-pipe
#include <poll.h>
#if defined(__APPLE__)
#include <util.h>  // forkpty lives here on macOS (BSD), not in <pty.h>
#else
#include <pty.h>
#endif
#include <signal.h>
#include <sys/ioctl.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>
#if defined(__linux__)
#include <sys/prctl.h>
#endif
#else
#define MEP_JOB_POSIX 0
#endif

#if defined(_WIN32)
#include <windows.h>

#include "base/sort.h"
#endif

#define MAX_PENDING_TASK_LINES 200000u
#define TASK_STACK_BYTES (64u * 1024u * 1024u)
// Backpressure cap for raw-mode (PTY/terminal) output: a child that writes
// faster than the main thread can drain job_drain_raw + on_stdout_raw
// (VTerm::Feed, whose per-byte cost includes scrolling the whole grid on
// every newline) would otherwise let the raw queue grow without bound --
// confirmed the hard way, piping `yes` into a :terminal grew mep to tens
// of GB of RSS within under two minutes. Past the cap the reader stops
// polling stdout, so the child blocks in write() on the (bounded) kernel
// buffer until the main thread catches up.
#define MAX_PENDING_RAW_BYTES (8u * 1024u * 1024u)

// A FIFO of raw stdout chunks.
typedef struct RawQueue {
    Str *items;
    size_t head, len, cap;  // live entries are items[head..len)
} RawQueue;

#if defined(_WIN32)
typedef struct WinState WinState;
#endif

struct MepJob {
    int pid;
    bool is_task;
    AtomicInt task_cancelled;
    size_t pending_lines_since_wake;  // task thread only
    JobTask task;
    Thread task_thread;
    bool task_thread_started;
    int stdout_fd, stderr_fd, stdin_fd;
    // job_write_stdin's queue for a non-blocking pipe stdin
    // (plans/PERFORMANCE_PLAN.md E1: a blocking write to a busy language
    // server froze the UI thread).
    Mutex stdin_mu;
    Str stdin_queue;
    bool stdin_nonblocking;
    bool raw_stdout;
    bool use_pty;
    StrList extra_env;  // name, value, name, value, ...
    Thread reader_thread;
    bool reader_started;
    Mutex mu;
    JobOutLines pending;
    RawQueue pending_raw;
    size_t pending_raw_bytes;
    AtomicInt finished, killed, stopping;
    int stop_fds[2];
    bool spawn_failed;
    int exit_code;
#if defined(_WIN32)
    WinState *windows;
#endif
};

void job_out_lines_free(JobOutLines *lines) {
    for (size_t i = 0; i < lines->len; i++) str_free(&lines->items[i].text);
    array_free(lines);
}

static MepJob *job_alloc(void) {
    MepJob *j = (MepJob *)xcalloc(1, sizeof *j);
    j->pid = -1;
    j->stdout_fd = j->stderr_fd = j->stdin_fd = -1;
    j->stop_fds[0] = j->stop_fds[1] = -1;
    j->exit_code = -1;
    mutex_init(&j->stdin_mu);
    mutex_init(&j->mu);
    return j;
}

static void mark_spawn_failed(MepJob *j) {
    j->spawn_failed = true;
    atomic_int_store(&j->finished, 1);
}

// Queues one line; the caller holds no lock.
static void push_line(MepJob *j, bool is_stderr, StrView text) {
    JobOutLine line;
    line.is_stderr = is_stderr;
    line.text = str_from(text);
    mutex_lock(&j->mu);
    array_push(&j->pending, line);
    mutex_unlock(&j->mu);
}

static void push_raw(MepJob *j, const char *data, size_t n) {
    mutex_lock(&j->mu);
    RawQueue *q = &j->pending_raw;
    if (q->head && q->head == q->len) q->head = q->len = 0;
    q->items = (Str *)array_grow_(q->items, &q->cap, q->len + 1, sizeof *q->items);
    q->items[q->len++] = str_from(sv_make(data, n));
    j->pending_raw_bytes += n;
    mutex_unlock(&j->mu);
}

#if MEP_JOB_POSIX || defined(_WIN32)
// Appends `data` to `partial`, splitting on '\n' (stripping a trailing
// '\r' for CRLF-emitting tools) and queuing each complete line. Leaves a
// trailing partial line in `partial` for the next chunk to complete.
static void feed_chunk(MepJob *j, Str *partial, const char *data, size_t len, bool is_stderr) {
    str_append_n(partial, data, len);
    size_t start = 0, pos;
    while ((pos = sv_find_char(str_view(partial), '\n', start)) != SV_NPOS) {
        size_t end = pos;
        if (end > start && partial->ptr[end - 1] == '\r') end--;
        push_line(j, is_stderr, sv_make(partial->ptr + start, end - start));
        start = pos + 1;
    }
    if (start) str_erase(partial, 0, start);
}
#endif

static void task_cancel(MepJob *j) {
    atomic_int_store(&j->task_cancelled, 1);
    if (j->task.cancel) j->task.cancel(j->task.ctx);
}

// --- Tasks -------------------------------------------------------------------------

static void task_push(MepJob *j, bool is_stderr, StrView line) {
    for (;;) {
        mutex_lock(&j->mu);
        if (j->pending.len < MAX_PENDING_TASK_LINES || atomic_int_load(&j->task_cancelled)) {
            JobOutLine l;
            l.is_stderr = is_stderr;
            l.text = str_from(line);
            array_push(&j->pending, l);
            mutex_unlock(&j->mu);
            break;
        }
        mutex_unlock(&j->mu);
        activity_wake_main_loop();
        thread_sleep_ms(2);
    }
    // Coalesced: one wake per batch is enough for the main loop to come and
    // drain, so don't pay for it on every line.
    if (j->pending_lines_since_wake++ % 256 == 0) activity_wake_main_loop();
}

void job_task_emit(MepJob *job, StrView line) { task_push(job, false, line); }
void job_task_emit_err(MepJob *job, StrView line) { task_push(job, true, line); }
bool job_task_cancelled(const MepJob *job) { return atomic_int_load(&job->task_cancelled) != 0; }

static void run_task(void *arg) {
    MepJob *j = (MepJob *)arg;
    j->exit_code = j->task.run ? j->task.run(j->task.ctx, j) : -1;
    atomic_int_store(&j->finished, 1);
    activity_wake_main_loop();
}

MepJob *job_spawn_task(JobTask task) {
    MepJob *j = job_alloc();
    j->is_task = true;
    j->task = task;
#if defined(__EMSCRIPTEN__)
    // No threads to lean on here: run it to completion right now. The
    // lines still only reach callbacks via the manager's poll, as for any
    // job.
    run_task(j);
#else
    // Its own big stack: a task may run mep's recursive-backtracking regex
    // (regex.h) over long lines, and a secondary thread's default stack
    // (512KB on macOS) overflows on a few hundred characters of `(a|b)*` --
    // measured. 64MB is address space, not memory: pages are only
    // committed as they are touched. (Windows kept its default.)
#if MEP_JOB_POSIX
    const size_t stack = TASK_STACK_BYTES;
#else
    const size_t stack = 0;
#endif
    if (thread_start_stack(&j->task_thread, run_task, j, stack)) j->task_thread_started = true;
    else mark_spawn_failed(j);
#endif
    return j;
}

// --- Processes ---------------------------------------------------------------------

#if MEP_JOB_POSIX

static void reader_loop(void *arg);

// In the child, right after fork: SIGTERM when mep goes (and at once, if it
// already went between the fork and here).
static void tie_to_parent(bool die_with_parent, pid_t parent_pid) {
#if defined(__linux__)
    if (!die_with_parent) return;
    prctl(PR_SET_PDEATHSIG, SIGTERM);
    if (getppid() != parent_pid) _exit(1);
#else
    (void)die_with_parent;
    (void)parent_pid;
#endif
}

static void child_exec(MepJob *j, char **cargv, const char *cwd) {
    if (cwd && cwd[0] && chdir(cwd) != 0) _exit(127);
    for (size_t i = 0; i + 1 < j->extra_env.len; i += 2)
        setenv(str_cstr(&j->extra_env.items[i]), str_cstr(&j->extra_env.items[i + 1]), 1);
    execvp(cargv[0], cargv);
    _exit(127);
}

static void close_pair(int *p) {
    close(p[0]);
    close(p[1]);
}

static void posix_spawn_job(MepJob *j, const char *const *argv, size_t argc, const char *cwd, bool die_with_parent) {
    const pid_t parent_pid = getpid();
    // O_CLOEXEC: this is mep's own wakeup channel, and a child holding its
    // write end open past exec would be one more fd in a terminal's
    // environment for no reason.
#if defined(__linux__)
    if (pipe2(j->stop_fds, O_CLOEXEC) != 0) j->stop_fds[0] = j->stop_fds[1] = -1;  // the 200ms poll timeout still bounds the stop
#else
    // macOS has no pipe2: pipe + FD_CLOEXEC after the fact. The gap
    // between the two calls only matters for a concurrent fork, and every
    // spawn happens on the thread creating the job -- the window is the
    // same one every other fcntl-after-open in this file accepts.
    if (pipe(j->stop_fds) != 0) {
        j->stop_fds[0] = j->stop_fds[1] = -1;  // the 200ms poll timeout still bounds the stop
    } else {
        fcntl(j->stop_fds[0], F_SETFD, FD_CLOEXEC);
        fcntl(j->stop_fds[1], F_SETFD, FD_CLOEXEC);
    }
#endif
    // Built before the fork, so the child only execs.
    char **cargv = (char **)xmalloc(xmul(argc + 1, sizeof *cargv));
    for (size_t i = 0; i < argc; i++) cargv[i] = (char *)argv[i];
    cargv[argc] = NULL;

    if (j->use_pty) {
        int master_fd = -1;
        // A real size from the start: the pane's own resize only arrives a
        // frame later, and a program that reads its width at startup sees 0
        // columns until then -- rlwrap refuses to run at all ("My terminal
        // reports width=0"), which killed a language UI console that lost
        // that race.
        struct winsize initial_ws;
        memset(&initial_ws, 0, sizeof initial_ws);
        initial_ws.ws_col = 80;
        initial_ws.ws_row = 24;
        const pid_t pid = forkpty(&master_fd, NULL, NULL, &initial_ws);
        if (pid < 0) {
            free(cargv);
            mark_spawn_failed(j);
            return;
        }
        if (pid == 0) {
            // Child: forkpty() already made the PTY slave our controlling
            // terminal and stdin/stdout/stderr -- just cwd + exec.
            setpgid(0, 0);
            tie_to_parent(die_with_parent, parent_pid);
            // Strip KITTY_* -- mep launched from a real kitty window
            // inherits these, and a shell that sees KITTY_INSTALLATION_DIR
            // set will unconditionally source kitty's shell-integration
            // script (common in .bashrc/.zshrc: `[ -n "$KITTY_INSTALLATION_
            // DIR" ] && source .../kitty.bash`), regardless of $TERM. That
            // script wraps its prompt additions in literal `\[...\]`
            // readline-invisibility markers and performs a terminal
            // handshake only real kitty answers; since this PTY isn't
            // kitty, the handshake never completes and the raw `\[`/`\]`
            // markers leak into the cell grid as visible text -- the "funny
            // characters ... lots of square brackets" bug. Clearing these
            // before exec makes the child correctly see itself as not
            // running inside kitty, matching reality.
            static const char *const kKitty[] = {"KITTY_WINDOW_ID",  "KITTY_PID",        "KITTY_INSTALLATION_DIR",
                                                 "KITTY_LISTEN_ON",  "KITTY_PUBLIC_KEY", "KITTY_SHELL_INTEGRATION"};
            for (size_t k = 0; k < sizeof kKitty / sizeof kKitty[0]; k++) unsetenv(kKitty[k]);
            child_exec(j, cargv, cwd);
        }
        // Parent: one fd serves as stdin (write) and the merged
        // stdout+stderr (read) -- a real PTY has no separate stderr
        // stream, matching what a terminal emulator would see.
        free(cargv);
        j->pid = (int)pid;
        j->stdin_fd = j->stdout_fd = master_fd;
        j->stderr_fd = -1;
        j->reader_started = thread_start(&j->reader_thread, reader_loop, j);
        return;
    }
    int in_pipe[2], out_pipe[2], err_pipe[2];
    if (pipe(in_pipe) != 0) {
        free(cargv);
        mark_spawn_failed(j);
        return;
    }
    if (pipe(out_pipe) != 0) {
        close_pair(in_pipe);
        free(cargv);
        mark_spawn_failed(j);
        return;
    }
    if (pipe(err_pipe) != 0) {
        close_pair(in_pipe);
        close_pair(out_pipe);
        free(cargv);
        mark_spawn_failed(j);
        return;
    }
    const pid_t pid = fork();
    if (pid < 0) {
        close_pair(in_pipe);
        close_pair(out_pipe);
        close_pair(err_pipe);
        free(cargv);
        mark_spawn_failed(j);
        return;
    }
    if (pid == 0) {
        // Child: wire pipes to std streams, cwd, exec. Any failure here
        // exits 127 (standard "command not found/exec failed" code) -- the
        // parent sees that via waitpid, not via a shared error channel.
        dup2(in_pipe[0], STDIN_FILENO);
        dup2(out_pipe[1], STDOUT_FILENO);
        dup2(err_pipe[1], STDERR_FILENO);
        close_pair(in_pipe);
        close_pair(out_pipe);
        close_pair(err_pipe);
        setpgid(0, 0);
        tie_to_parent(die_with_parent, parent_pid);
        child_exec(j, cargv, cwd);
    }
    // Parent.
    free(cargv);
    j->pid = (int)pid;
    close(in_pipe[0]);
    close(out_pipe[1]);
    close(err_pipe[1]);
    j->stdin_fd = in_pipe[1];
    // Our end only (the child's read end is a separate file description):
    // job_write_stdin queues what a full pipe will not take instead of
    // blocking.
    const int fl = fcntl(j->stdin_fd, F_GETFL);
    if (fl >= 0 && fcntl(j->stdin_fd, F_SETFL, fl | O_NONBLOCK) == 0) j->stdin_nonblocking = true;
    j->stdout_fd = out_pipe[0];
    j->stderr_fd = err_pipe[0];
    j->reader_started = thread_start(&j->reader_thread, reader_loop, j);
}

#endif  // MEP_JOB_POSIX

#if defined(_WIN32)
#include "job_win.inc"
#endif

MepJob *job_spawn(const char *const *argv, size_t argc, const char *cwd, const JobSpawnOptions *opts) {
    MepJob *j = job_alloc();
    const bool use_pty = opts && opts->use_pty;
    j->raw_stdout = (opts && opts->raw_stdout) || use_pty;
    j->use_pty = use_pty;
    if (opts)
        for (size_t i = 0; i < opts->n_env * 2; i++) strlist_push(&j->extra_env, opts->env[i]);
    const bool die_with_parent = opts && opts->die_with_parent;
#if MEP_JOB_POSIX
    if (argc == 0) {
        mark_spawn_failed(j);
        return j;
    }
    posix_spawn_job(j, argv, argc, cwd, die_with_parent);
#elif defined(_WIN32)
    (void)die_with_parent;
    if (use_pty) win_spawn_pty(j, argv, argc, cwd);
    else win_spawn_pipes(j, argv, argc, cwd);
#else
    (void)argv;
    (void)argc;
    (void)cwd;
    (void)die_with_parent;
    mark_spawn_failed(j);
#endif
    return j;
}

static void signal_child(MepJob *j, int sig) {
#if MEP_JOB_POSIX
    if (j->pid <= 0) return;
    kill((pid_t)j->pid, sig);
    kill((pid_t)-j->pid, sig);
#else
    (void)j;
    (void)sig;
#endif
}

void job_kill(MepJob *j) {
    if (j->is_task) {
        if (!atomic_int_load(&j->finished)) {
            atomic_int_store(&j->killed, 1);
            task_cancel(j);
        }
        return;
    }
#if MEP_JOB_POSIX
    if (j->pid > 0 && !atomic_int_load(&j->finished)) {
        atomic_int_store(&j->killed, 1);
        // A PTY job is a terminal session, and SIGHUP -- the hangup a real
        // terminal emulator delivers when its window closes -- is the
        // signal an interactive shell actually acts on: bash and zsh
        // deliberately ignore SIGTERM as job-control shells (measured on
        // this machine's login shell: SIGHUP gone in 5ms, SIGTERM still
        // running 3s later). Without the hangup, one :terminal pane left
        // open made every quit sit through shutdown_all's entire grace
        // period and die only to the SIGKILL at the end of it -- half a
        // second added to :qa for a shell sitting at its prompt. SIGTERM
        // still follows, for a non-shell child that ignores hangups but
        // would exit on a terminate.
        if (j->use_pty) signal_child(j, SIGHUP);
        signal_child(j, SIGTERM);
    }
#elif defined(_WIN32)
    win_kill(j);
#endif
}

void job_interrupt(MepJob *j) {
#if MEP_JOB_POSIX
    if (j->pid > 0 && !atomic_int_load(&j->finished)) kill((pid_t)-j->pid, SIGINT);
#elif defined(_WIN32)
    if (j->use_pty) job_write_stdin(j, SV_LIT("\x03"));
#else
    (void)j;
#endif
}

void job_kill_hard(MepJob *j) {
    if (j->is_task) {
        job_kill(j);
        return;
    }
#if MEP_JOB_POSIX
    if (j->pid > 0 && !atomic_int_load(&j->finished)) {
        atomic_int_store(&j->killed, 1);
        signal_child(j, SIGKILL);
    }
#elif defined(_WIN32)
    job_kill(j);
#endif
}

void job_request_stop(MepJob *j) {
    atomic_int_store(&j->stopping, 1);
    task_cancel(j);
#if MEP_JOB_POSIX
    // Unblocks a reader parked in poll() right now; the flag above is what
    // it then acts on, so a failed/short write costs only the wait for
    // that poll's own timeout.
    if (j->stop_fds[1] >= 0) {
        const char byte = 0;
        const ssize_t written = write(j->stop_fds[1], &byte, 1);
        (void)written;
    }
#endif
}

void job_free(MepJob *j) {
    if (!j) return;
    if (j->is_task) {
        task_cancel(j);
        if (j->task_thread_started) thread_join(&j->task_thread);
    } else {
#if MEP_JOB_POSIX
        if (!atomic_int_load(&j->finished)) job_kill(j);
        // Before the join: nothing can consume this job's output any more,
        // so the reader thread has no reason to keep waiting for an EOF it
        // may never see (backlogged raw output, a PTY slave held open by a
        // process that escaped the process group) -- see job_request_stop.
        job_request_stop(j);
        if (j->reader_started) thread_join(&j->reader_thread);
        if (j->stdin_fd >= 0) close(j->stdin_fd);
        for (int i = 0; i < 2; i++)
            if (j->stop_fds[i] >= 0) close(j->stop_fds[i]);
#elif defined(_WIN32)
        win_close(j);
#endif
    }
    if (j->task.free) j->task.free(j->task.ctx);
    job_out_lines_free(&j->pending);
    for (size_t i = j->pending_raw.head; i < j->pending_raw.len; i++) str_free(&j->pending_raw.items[i]);
    free(j->pending_raw.items);
    strlist_free(&j->extra_env);
    str_free(&j->stdin_queue);
    mutex_destroy(&j->mu);
    mutex_destroy(&j->stdin_mu);
    free(j);
}

bool job_finished(const MepJob *j) { return atomic_int_load(&j->finished) != 0; }
int job_exit_code(const MepJob *j) { return j->exit_code; }
bool job_killed(const MepJob *j) { return atomic_int_load(&j->killed) != 0; }
bool job_spawn_failed(const MepJob *j) { return j->spawn_failed; }
int job_pid(const MepJob *j) { return j->pid; }

bool job_write_stdin(MepJob *j, StrView data) {
#if MEP_JOB_POSIX
    bool ok = true;
    mutex_lock(&j->stdin_mu);
    if (j->stdin_fd < 0) {
        ok = false;
    } else if (!j->stdin_nonblocking) {
        size_t off = 0;
        while (off < data.len) {
            const ssize_t n = write(j->stdin_fd, data.ptr + off, data.len - off);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) {
                ok = false;
                break;
            }
            off += (size_t)n;
        }
    } else if (j->stdin_queue.len) {
        // Behind earlier queued bytes: keep the order.
        str_append(&j->stdin_queue, data);
    } else {
        size_t off = 0;
        while (off < data.len) {
            const ssize_t n = write(j->stdin_fd, data.ptr + off, data.len - off);
            if (n > 0) {
                off += (size_t)n;
                continue;
            }
            if (n < 0 && errno == EINTR) continue;
            if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
                str_append(&j->stdin_queue, sv_tail(data, off));
                break;
            }
            ok = false;
            break;
        }
    }
    mutex_unlock(&j->stdin_mu);
    return ok;
#elif defined(_WIN32)
    return win_write_stdin(j, data);
#else
    (void)j;
    (void)data;
    return false;
#endif
}

void job_flush_stdin(MepJob *j) {
#if MEP_JOB_POSIX
    mutex_lock(&j->stdin_mu);
    if (j->stdin_fd >= 0 && j->stdin_queue.len) {
        size_t off = 0;
        bool gone = false;
        while (off < j->stdin_queue.len) {
            const ssize_t n = write(j->stdin_fd, j->stdin_queue.ptr + off, j->stdin_queue.len - off);
            if (n > 0) {
                off += (size_t)n;
                continue;
            }
            if (n < 0 && errno == EINTR) continue;
            if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) break;
            // The child closed its end: nothing queued can be delivered now.
            gone = true;
            break;
        }
        if (gone) str_clear(&j->stdin_queue);
        else str_erase(&j->stdin_queue, 0, off);
    }
    mutex_unlock(&j->stdin_mu);
#else
    (void)j;
#endif
}

size_t job_stdin_pending(MepJob *j) {
    mutex_lock(&j->stdin_mu);
    const size_t n = j->stdin_queue.len;
    mutex_unlock(&j->stdin_mu);
    return n;
}

void job_close_stdin(MepJob *j) {
#if MEP_JOB_POSIX
    // A PTY's stdin/stdout share one fd -- closing it would kill the read
    // side too, which makes no sense for an interactive terminal (unlike a
    // one-shot pipe job like `git apply`, nothing here ever wants to signal
    // EOF to a shell by closing its input).
    if (j->use_pty) return;
    mutex_lock(&j->stdin_mu);
    if (j->stdin_fd >= 0) {
        // EOF comes after everything written so far (a one-shot job such
        // as `git apply` reads to EOF): deliver the queue, blocking, first.
        if (j->stdin_queue.len) {
            const int fl = fcntl(j->stdin_fd, F_GETFL);
            if (fl >= 0) fcntl(j->stdin_fd, F_SETFL, fl & ~O_NONBLOCK);
            size_t off = 0;
            while (off < j->stdin_queue.len) {
                const ssize_t n = write(j->stdin_fd, j->stdin_queue.ptr + off, j->stdin_queue.len - off);
                if (n < 0 && errno == EINTR) continue;
                if (n <= 0) break;
                off += (size_t)n;
            }
            str_clear(&j->stdin_queue);
        }
        close(j->stdin_fd);
        j->stdin_fd = -1;
    }
    mutex_unlock(&j->stdin_mu);
#elif defined(_WIN32)
    win_close_stdin(j);
#else
    (void)j;
#endif
}

int job_pty_foreground_busy(const MepJob *j) {
#if MEP_JOB_POSIX
    if (!j->use_pty || j->stdout_fd < 0 || j->pid <= 0) return -1;
    // forkpty() made the child a session leader, so its process group id
    // is its pid; any other foreground group is a job it started.
    const pid_t fg = tcgetpgrp(j->stdout_fd);
    if (fg < 0) return -1;
    return fg != (pid_t)j->pid ? 1 : 0;
#else
    (void)j;
    return -1;
#endif
}

void job_resize_pty(MepJob *j, int cols, int rows) {
#if MEP_JOB_POSIX
    if (!j->use_pty || j->stdout_fd < 0) return;
    struct winsize ws;
    memset(&ws, 0, sizeof ws);
    ws.ws_col = (unsigned short)(cols > 1 ? cols : 1);
    ws.ws_row = (unsigned short)(rows > 1 ? rows : 1);
    ioctl(j->stdout_fd, TIOCSWINSZ, &ws);
#elif defined(_WIN32)
    win_resize(j, cols, rows);
#else
    (void)j;
    (void)cols;
    (void)rows;
#endif
}

void job_drain_lines(MepJob *j, JobOutLines *out) {
    mutex_lock(&j->mu);
    if (out->len == 0) {
        // Take the whole queue.
        const JobOutLines tmp = *out;
        *out = j->pending;
        j->pending = tmp;
    } else {
        array_reserve(out, out->len + j->pending.len);
        memcpy(out->items + out->len, j->pending.items, j->pending.len * sizeof *out->items);
        out->len += j->pending.len;
        j->pending.len = 0;
    }
    mutex_unlock(&j->mu);
}

void job_drain_raw(MepJob *j, size_t max_bytes, size_t max_newlines, StrList *out) {
    mutex_lock(&j->mu);
    RawQueue *q = &j->pending_raw;
    size_t bytes = 0, newlines = 0;
    while (q->head < q->len && bytes < max_bytes && newlines < max_newlines) {
        Str chunk = q->items[q->head++];
        bytes += chunk.len;
        // Only counted when a ceiling actually applies: for the unlimited
        // default (every consumer but a terminal) this loop is the old
        // "take everything", and scanning the bytes for newlines would be
        // pure waste.
        if (max_newlines != SIZE_MAX)
            for (size_t i = 0; i < chunk.len; i++) newlines += chunk.ptr[i] == '\n';
        j->pending_raw_bytes -= chunk.len;
        out->items = (Str *)array_grow_(out->items, &out->cap, out->len + 1, sizeof *out->items);
        out->items[out->len++] = chunk;  // moved, not copied
    }
    if (q->head == q->len) q->head = q->len = 0;
    mutex_unlock(&j->mu);
}

bool job_has_pending_raw(MepJob *j) {
    mutex_lock(&j->mu);
    const bool any = j->pending_raw.head < j->pending_raw.len;
    mutex_unlock(&j->mu);
    return any;
}

#if MEP_JOB_POSIX
static bool raw_backlogged(MepJob *j) {
    mutex_lock(&j->mu);
    const bool b = j->pending_raw_bytes >= MAX_PENDING_RAW_BYTES;
    mutex_unlock(&j->mu);
    return b;
}

// The reader thread: polls the child's stdout/stderr, splits stdout into
// lines (or queues raw chunks in raw mode) and stderr into lines until both
// fds are closed (or job_request_stop asks it to stop early); then waits for
// the child to exit and records its exit code, marking the job finished.
static void reader_loop(void *arg) {
    MepJob *j = (MepJob *)arg;
    Str stdout_partial = STR_INIT, stderr_partial = STR_INIT;
    bool out_open = true, err_open = j->stderr_fd >= 0;  // PTY mode has no separate stderr fd
    char buf[4096];

    while (out_open || err_open) {
        // Asked to stop (job being freed / mep shutting down): leave the
        // fds to job_free rather than waiting for an EOF that the
        // backpressure branch below, or a PTY slave still open somewhere,
        // may never let this loop observe. Checked before the poll so the
        // worst case is one 200ms timeout, not forever.
        if (atomic_int_load(&j->stopping)) break;
        // Backpressure (see MAX_PENDING_RAW_BYTES): while raw-mode output is
        // backlogged past the cap, simply don't ask poll() about stdout this
        // round -- the child's own write()s block once the PTY's kernel
        // buffer (bounded, unlike our queue) fills up, so it naturally
        // stalls until job_drain_raw catches up instead of mep buffering an
        // unbounded amount of unprocessed output in RAM. Re-checked every
        // iteration (the same 200ms poll timeout below already paces this
        // loop), so reading resumes the moment the main thread drains
        // enough to drop back under the cap.
        const bool out_backlogged = out_open && j->raw_stdout && raw_backlogged(j);
        struct pollfd fds[3];
        nfds_t nfds = 0;
        int out_idx = -1, err_idx = -1;
        if (out_open && !out_backlogged) {
            fds[nfds].fd = j->stdout_fd;
            fds[nfds].events = POLLIN;
            fds[nfds].revents = 0;
            out_idx = (int)nfds++;
        }
        if (err_open) {
            fds[nfds].fd = j->stderr_fd;
            fds[nfds].events = POLLIN;
            fds[nfds].revents = 0;
            err_idx = (int)nfds++;
        }
        // request_stop's self-pipe: watched so a stop lands at once rather
        // than at the end of this poll's timeout (which, with stdout left
        // out of the set by the backpressure branch above, is all this
        // loop would otherwise be waiting on).
        if (j->stop_fds[0] >= 0) {
            fds[nfds].fd = j->stop_fds[0];
            fds[nfds].events = POLLIN;
            fds[nfds].revents = 0;
            nfds++;
        }
        const int rc = poll(fds, nfds, 200);  // 200ms so a kill mid-read isn't stuck forever
        if (rc < 0) break;
        if (atomic_int_load(&j->stopping)) break;
        if (rc > 0) activity_wake_main_loop();  // output (or its end) for the main loop to pick up

        if (out_open && out_idx >= 0 && (fds[out_idx].revents & (POLLIN | POLLHUP | POLLERR))) {
            const ssize_t n = read(j->stdout_fd, buf, sizeof buf);
            if (n <= 0) {
                if (!j->raw_stdout && stdout_partial.len) push_line(j, false, str_view(&stdout_partial));
                close(j->stdout_fd);
                out_open = false;
            } else if (j->raw_stdout) {
                push_raw(j, buf, (size_t)n);
            } else {
                feed_chunk(j, &stdout_partial, buf, (size_t)n, false);
            }
        }
        if (err_open && err_idx >= 0 && (fds[err_idx].revents & (POLLIN | POLLHUP | POLLERR))) {
            const ssize_t n = read(j->stderr_fd, buf, sizeof buf);
            if (n <= 0) {
                if (stderr_partial.len) push_line(j, true, str_view(&stderr_partial));
                close(j->stderr_fd);
                err_open = false;
            } else {
                feed_chunk(j, &stderr_partial, buf, (size_t)n, true);
            }
        }
    }
    str_free(&stdout_partial);
    str_free(&stderr_partial);

    int status = 0;
    if (atomic_int_load(&j->stopping)) {
        // Stopped early, so the child may well still be alive -- a
        // blocking waitpid here would just move the hang this bail-out
        // exists to prevent from poll() to waitpid(). Reap it if it goes
        // promptly (the usual case: shutdown_all has already SIGTERMed and
        // SIGKILLed it), escalate to SIGKILL ourselves if it hasn't, and
        // give up after that rather than hold up mep's exit -- an unreaped
        // child is inherited by init, which reaps it. The 700ms escalation
        // deliberately sits *after* shutdown_all's own 500ms
        // grace-then-SIGKILL, so quitting mep keeps giving children exactly
        // the grace period that sets; it is here for the standalone
        // job_free case (a terminal pane closed one at a time), where
        // nothing else escalates a SIGTERM the child ignores.
        const int64_t start = time_monotonic_ns();
        bool escalated = false;
        for (;;) {
            if (waitpid((pid_t)j->pid, &status, WNOHANG) != 0) break;  // reaped, or already gone
            const int64_t waited_ms = (time_monotonic_ns() - start) / 1000000;
            if (waited_ms >= 1200) return;
            if (!escalated && waited_ms >= 700) {
                escalated = true;
                job_kill_hard(j);
            }
            thread_sleep_ms(5);
        }
    } else {
        waitpid((pid_t)j->pid, &status, 0);
    }
    j->exit_code = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
    atomic_int_store(&j->finished, 1);
    activity_wake_main_loop();
}
#endif  // MEP_JOB_POSIX

// --- The manager ---------------------------------------------------------------------

typedef struct JobEntry {
    int id;
    MepJob *job;
    JobCallbacks callbacks;
    bool exit_reported;
    Str debug_cmd;  // argv joined, for MEP_PDF_PROF diagnostics only
} JobEntry;

static struct {
    JobEntry *items;
    size_t len, cap;
} g_jobs;
static int g_next_id = 1;

static int add_entry(MepJob *job, const JobCallbacks *callbacks, Str debug_cmd) {
    JobEntry e;
    memset(&e, 0, sizeof e);
    e.id = g_next_id++;
    e.job = job;
    if (callbacks) e.callbacks = *callbacks;
    e.debug_cmd = debug_cmd;
    array_push(&g_jobs, e);
    return e.id;
}

static void drop_entry(JobEntry *e) {
    job_free(e->job);
    if (e->callbacks.ctx_free) e->callbacks.ctx_free(e->callbacks.ctx);
    str_free(&e->debug_cmd);
}

int job_manager_spawn(const char *const *argv, size_t argc, const char *cwd, const JobCallbacks *callbacks,
                      bool use_pty, const StrView *env, size_t n_env, bool die_with_parent) {
    Str debug = STR_INIT;
    for (size_t i = 0; i < argc; i++) {
        str_append_cstr(&debug, argv[i]);
        str_push(&debug, ' ');
    }
    JobSpawnOptions o;
    o.raw_stdout = callbacks && callbacks->on_stdout_raw != NULL;
    o.use_pty = use_pty;
    o.die_with_parent = die_with_parent;
    o.env = env;
    o.n_env = n_env;
    return add_entry(job_spawn(argv, argc, cwd, &o), callbacks, debug);
}

int job_manager_spawn_task(JobTask task, const JobCallbacks *callbacks, const char *debug_name) {
    JobCallbacks cb;
    memset(&cb, 0, sizeof cb);
    if (callbacks) cb = *callbacks;
    cb.on_stdout_raw = NULL;  // a task only ever emits lines
    return add_entry(job_spawn_task(task), &cb, str_from_cstr(debug_name ? debug_name : ""));
}

static MepJob *find(int id) {
    for (size_t i = 0; i < g_jobs.len; i++)
        if (g_jobs.items[i].id == id) return g_jobs.items[i].job;
    return NULL;
}

void job_manager_resize_pty(int id, int cols, int rows) {
    MepJob *j = find(id);
    if (j) job_resize_pty(j, cols, rows);
}

int job_manager_pty_foreground_busy(int id) {
    MepJob *j = find(id);
    return j ? job_pty_foreground_busy(j) : -1;
}

bool job_manager_write_stdin(int id, StrView data) {
    MepJob *j = find(id);
    return j ? job_write_stdin(j, data) : false;
}

size_t job_manager_stdin_pending(int id) {
    MepJob *j = find(id);
    return j ? job_stdin_pending(j) : 0;
}

void job_manager_close_stdin(int id) {
    MepJob *j = find(id);
    if (j) job_close_stdin(j);
}

void job_manager_kill(int id) {
    MepJob *j = find(id);
    if (j) job_kill(j);
}

void job_manager_kill_hard(int id) {
    MepJob *j = find(id);
    if (j) job_kill_hard(j);
}

void job_manager_interrupt(int id) {
    MepJob *j = find(id);
    if (j) job_interrupt(j);
}

bool job_manager_is_running(int id) {
    MepJob *j = find(id);
    return j ? !job_finished(j) : false;
}

bool job_manager_spawn_failed(int id) {
    MepJob *j = find(id);
    return j ? job_spawn_failed(j) : true;
}

int job_manager_pid(int id) {
    MepJob *j = find(id);
    return j ? job_pid(j) : -1;
}

static double ms_since(int64_t t0) { return (double)(time_monotonic_ns() - t0) / 1e6; }

void job_manager_poll_all(void) {
    // Index-based, over a size snapshotted before the loop starts -- a
    // callback below is free to call mep.job_start again (org-babel's own
    // compiled-language chaining, kBuiltinOrgBabel, already does this from
    // its compile job's on_exit; kBuiltinOrgLatex's tectonic->pdftoppm
    // chain does too), which re-enters spawn and can append to the entries
    // *while this very loop is iterating them*. Holding a pointer into the
    // entry array across that call would read freed memory the moment the
    // append reallocates it (confirmed in the C++ original: reproducibly
    // segfaulted once enough jobs were in flight at once). So each entry
    // is re-indexed fresh after any callback, its callbacks are copied to a
    // local before being invoked, and the job pointer (heap-owned, freed
    // only when its entry is dropped after this loop) is held in a local.
    // Snapshotting `n` also means a job started *by* a callback this frame
    // is simply left for the next frame's poll.
    static int prof = -1;
    if (prof < 0) prof = getenv("MEP_PDF_PROF") != NULL;
    const size_t n = g_jobs.len;
    for (size_t i = 0; i < n; i++) {
        const int64_t j0 = time_monotonic_ns();
        double t_raw = 0, t_lines = 0, t_exit = 0;
        size_t n_lines = 0;
        MepJob *job = g_jobs.items[i].job;
        const JobCallbacks cb = g_jobs.items[i].callbacks;
        // Stdin a full pipe would not take when it was written.
        job_flush_stdin(job);
        // Read before draining, not after: the reader thread queues its
        // last lines and only then sets finished, so a job seen finished
        // here has nothing more coming and the drains below take all of it.
        // Checked after them instead, the thread could queue the tail and
        // finish in between -- on_exit would run and the entry be dropped
        // with that tail never delivered (a 1.3MB `ctest
        // --show-only=json-v1` listing lost its last 20k lines this way, so
        // the Tests panel couldn't parse it).
        const bool finished = job_finished(job);
        if (cb.on_stdout_raw && (!cb.should_poll_raw || cb.should_poll_raw(cb.ctx))) {
            // 0 means "no ceiling" (see JobCallbacks).
            StrList chunks = STRLIST_INIT;
            job_drain_raw(job, cb.max_raw_bytes_per_poll ? cb.max_raw_bytes_per_poll : SIZE_MAX,
                          cb.max_raw_newlines_per_poll ? cb.max_raw_newlines_per_poll : SIZE_MAX, &chunks);
            for (size_t k = 0; k < chunks.len; k++) {
                activity_note();
                cb.on_stdout_raw(cb.ctx, str_view(&chunks.items[k]));
            }
            strlist_free(&chunks);
        }
        if (prof) t_raw = ms_since(j0);
        const int64_t l0 = time_monotonic_ns();
        JobOutLines lines = {NULL, 0, 0};
        job_drain_lines(job, &lines);
        for (size_t k = 0; k < lines.len; k++) {
            ++n_lines;
            activity_note();
            if (lines.items[k].is_stderr) {
                if (cb.on_stderr) cb.on_stderr(cb.ctx, str_view(&lines.items[k].text));
            } else {
                if (cb.on_stdout) cb.on_stdout(cb.ctx, str_view(&lines.items[k].text));
            }
        }
        job_out_lines_free(&lines);
        if (prof) t_lines = ms_since(l0);
        const int64_t e0 = time_monotonic_ns();
        // A finished job whose raw-stdout consumer is applying backpressure
        // (should_poll_raw returned false above) may still hold chunks the
        // consumer has not taken: reporting the exit now would drop the
        // entry (below) with that tail unread, so the consumer sees EOF
        // early. Keep the entry until it has drained everything -- finished
        // is only set once both pipes hit EOF (the reader), so "finished and
        // nothing pending" really is "everything delivered". (The YouTube
        // audio decoder hit this on every short video and at the end of
        // every long one: ffmpeg finished while the player still held two
        // seconds of PCM in its queue, and the rest of the track vanished.)
        const bool raw_tail_pending = cb.on_stdout_raw && job_has_pending_raw(job);
        if (finished && !g_jobs.items[i].exit_reported && !raw_tail_pending) {
            g_jobs.items[i].exit_reported = true;
            activity_note();
            if (cb.on_exit) {
                const int code = job_killed(job) || job_spawn_failed(job) ? -1 : job_exit_code(job);
                cb.on_exit(cb.ctx, code);
            }
        }
        if (prof) {
            t_exit = ms_since(e0);
            const double total = ms_since(j0);
            if (total > 500.0)
                fprintf(stderr, "[PDFPROF] job[%d] '%s': total %.0f ms (raw %.0f, lines %.0f/%zu, exit %.0f)\n",
                        g_jobs.items[i].id, str_cstr(&g_jobs.items[i].debug_cmd), total, t_raw, t_lines, n_lines,
                        t_exit);
        }
    }
    // Drop the entries whose exit callback has fired, keeping the order.
    size_t keep = 0;
    for (size_t i = 0; i < g_jobs.len; i++) {
        if (g_jobs.items[i].exit_reported) drop_entry(&g_jobs.items[i]);
        else g_jobs.items[keep++] = g_jobs.items[i];
    }
    g_jobs.len = keep;
}

static bool any_still_running(void) {
    for (size_t i = 0; i < g_jobs.len; i++)
        if (!job_finished(g_jobs.items[i].job)) return true;
    return false;
}

void job_manager_shutdown_all(int grace_ms) {
#if MEP_JOB_POSIX
    for (size_t i = 0; i < g_jobs.len; i++) {
        MepJob *j = g_jobs.items[i].job;
        if (!job_finished(j)) job_kill(j);
        // Up front rather than leaving it to each job_free below: every
        // reader thread then unwinds concurrently with the grace period
        // instead of costing a poll timeout each, in series.
        job_request_stop(j);
    }
    const int64_t deadline = time_monotonic_ns() + (int64_t)grace_ms * 1000000;
    while (any_still_running() && time_monotonic_ns() < deadline) thread_sleep_ms(20);
    for (size_t i = 0; i < g_jobs.len; i++)
        if (!job_finished(g_jobs.items[i].job)) job_kill_hard(g_jobs.items[i].job);
#else
    (void)grace_ms;
#endif
    // Each job_free joins its reader thread; by now every child is either
    // already dead or has just been SIGKILLed, so those joins return
    // promptly instead of the unbounded wait a bare SIGTERM alone could
    // leave behind.
    for (size_t i = 0; i < g_jobs.len; i++) drop_entry(&g_jobs.items[i]);
    g_jobs.len = 0;
}
